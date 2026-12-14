# split=8 全闭包修复实现报告（REQ-01M9SCS8AKZ550C33N1R0FNG90）

- 日期：2026-12-15
- 代码树：`E:\Projects\amayui-re-dev`（HEAD `b971d6ec`；`lifts_iat.h` 的 C1 未提交改动保留未动）
- 日志：`E:\Projects\amayui-re\.tmp\v13-wndproc\split8\`（从 dev 的 `.tmp` 复制；报告为本文件）
- 未 commit / 未 push / 未改 `data/**` `docs/**` `corpus/**` / 未碰 `out-user/` / 未 kill 非本会话进程
- 结论：**ON / split=8 全闭包形状已生成、`--verify-split` OK、8 个 part `clang -c -O2 -flto` 编译链接成功、boot-240 指纹全对**。`max-part=20,341,728 B`（< 20,971,520 B，余量 629,792 B）；未改上界 / SPLIT。
- ⚠ 唯一需要父级注意：**dev 还原后的 OFF 产物与 main 现成 `out/aot` 基线逐字节不同**；经核对 main 基线来自不同输入/旧生成器（pin 10510 vs dev 8331、S7/resume-tail 统计与分桶均不同、mtime 2026-12-14 10:19），不是同环境字节基线。未为对齐改任何文件（详见 §6）。

## 1. 改动文件 / 符号

### `apps/emulator-lift/src/gen/lift_gen_emit.cpp`
- `FnEmit`：构造函数新增 `split_external_support` 参数 + 同名字段（缺省 false）；新增 `std::string runSupportOnly()`（只发 support 文本，不动 stats）；`emitProtoShimShells` 在 split>1 时发 `define`（外部 linkage），split=1/OFF 保持 `define internal`。
- `emitBodies`：新增参数 `externalize_support`、`eff_selected`（返回 `--proto-dabi-skip-unsupported` 剔除后的**实际 specialized 幸存者集合** `eff_proto.proto_dabi_eas`）；split>1 时不再把 support 嵌进 chunk；OFF/split=1 原路径不变。
- 新增 `stripIrLineComments()`（剥 IR `;` 行注释后再扫符号，避免注释误报）。
- `emitModuleSplit`：
  - 新形状门控：`const bool split_support = split > 1 && !eff_selected.empty();`；OFF / split=1 / 实际 selected=0 走原分桶与原文拼装（原 `@lift_cc_` 扫描保留）。
  - support 完整块（4 类型 + 807 个 `%g_*` 类型 + 16 条 runtime declare + `@lookup_entry`/`@lift_enter`/sync/present/42 个 shim 壳）**只发一次**、放 part0、置于所有 body 之前；part0 不再重复同名内容；跨份 declare 插在 support 定义之前。
  - 非 support 份：最小 header = 4 个基础类型 + **该份引用到的** `%g_<hx>_in/_out`（closure 时）+ 同一份 16 条 runtime declare；空份纯 prologue。
  - 跨份 declare：`@lift_cc_<root>`（保留原有子串扫描，覆盖 `ptr @lift_cc_` 地址引用）、`@lift_old_<EA>`（新增）、`@g_<hx>_s`（新增，带 `%g_*_in/_out`）、`@g_<hx>` thunk（support 份对不在本份定义的全部 selected root 发 `declare %GuestRet @g_<hx>(ptr, ptr, i32)`，并做泛化扫描）、`@shim_p0_<slot>`（非 support 份按引用 declare）、`@lift_enter`（非 support 份 declare）；用 `defined`/`declared` 集合去重并扣除本份定义。
  - 删除旧的“`@g_<hx>_s` 必须在同份定义”断言与错误文案。
  - 分桶：support 块所在首个选中分量固定 part0（support 字节计入 part0 负载）；其余分量按 `(chunk 大小降序, root EA 升序)` 做确定性 LPT（最小负载、最小桶号 tie-break）；保证 split<=components 无空桶。buckets 内仍按原始分量顺序拼接。
  - `emitProtoShimShells` 注释同步更新为 split>1 外部 linkage / per-part declare。

### `apps/emulator-lift/src/gen/lift_gen_emit.h`
- `emitModuleSplit` 注释更新为新旧分桶规则（OFF 旧贪心 / ON split>1 support+首选中 part0 + LPT）；无 API 签名变化。

### `apps/emulator-lift/src/gen/lift_gen.cpp`
- manifest 写出：空份（`part_roots[i].empty()`）首/末根写 `-`（先 `front()/back()` 空守卫；不写 `0x00000000`、不补哑 root、不少发份）；非空份输出保持原样。
- 第三行分桶注释改为条件写：`stats.proto_dabi_specialized != 0`（即 ON）写新 LPT/support 说明，否则保留旧文本（OFF manifest 字节不变）。
- `verifyAotSplit`：解析 `f[6]/f[7]`；`functions==0` 仅接受两者均 `-`；`functions!=0` 要求均为 `0x[0-9A-Fa-f]+` 且不能是 `-`；其余字段/上界/sha/Σ/派发表/可派发判据不变。
- `kMaxPartBytes` 注释统一为 `20 MiB（20,971,520 B；固定上界）`（数值未改）。

### `apps/emulator-lift/tests/cmake/lift_aot_split.cmake`
- 同步首/末根字段校验（`list(GET _f 6/7)`；空份 `-`、非空份 `0x<hex>`）。
- 20 MiB 口径注释与错误文案改为固定 20 MiB / 20,971,520 B（去掉“max(20 MB, 最大分量)”错误口径）。

### `tools/test/tail-handoff.test.mjs`
- S2 旧“每份未定义 `@g_<EA>_s` 必须在同份定义”测试改为新 declare 路线源码形态断言（无旧断言/文案；`addDecl` 扣定义/去重；`@lift_old_`、`@g_*_s`、`@g_<hx>` thunk、`@shim_p0_*`、`@lift_enter` declare；`eff_selected`；`split_support`；LPT；OFF 原分支）。
- S1 的 `@lift_proto_handoff` 计数改为按 **call** 计数（仍只允许 1 条 call；允许 support/header 两处 declare 文本），避免新增每份 header 造成误红。

## 2. 分提交建议（父级执行；本会话未提交）

1. `fix: split manifest empty parts use '-'`：
   - `lift_gen.cpp` 的 manifest 空份 `-` + `verifyAotSplit` 根字段条件 + `kMaxPartBytes` 口径注释；
   - `tests/cmake/lift_aot_split.cmake`。
   （可独立先落；只修空桶崩溃，不单独解决 20 MiB。）
2. `fix: split8 distribute D components + per-part support/declare`：
   - `lift_gen_emit.cpp/.h`（support 拆分/跨份 declare/LPT/shim 外部化/旧断言删除）；
   - `lift_gen.cpp` 条件 manifest 分桶注释（随 ON 形状）；
   - `tools/test/tail-handoff.test.mjs`。
3. 不需要上界/SPLIT 裁决提交（本轮未改）；不新增 CTest / mutation 条目。

## 3. ON / split=8 生成与验证命令/读数

配置（dev）：
```powershell
cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"
```
- configure exit 0。
- `cmake --build out --target emulator-lift-aot-generated`：exit 0。
  - `lift-gen --check: ... roots=1332 soft-roots=7132(call=2579 store-imm=454 data-ptr=2856 jmptab=665 jmptab-item=578) blocks=74664 tables=70 passes=2 out-of-text=0 undecodable=0 order=ok entry=present => PASS`
  - `proto-dabi: specialized=807 skipped=525 of 1332`（与既有 807/525 一致）
  - skip 读数：`skip 0x4B92F0 ... v13 S5: call site 0x4B967B matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004B967B`；`skip 0x4B99B7 ... call site 0x4B9A17 matches no migrated shape ... @ 0x004B9A17`
  - `proto-dabi-handoff-sites: hook=0 dyn=335 ... total=335`；`proto-dabi-tail: candidates-droot=13 ... transferred-droot=13 ... candidates-uref=89 ... transferred-uref=89`
  - 产品命令带 `--quiet` ⇒ 未出现 `[shim-shell] slots=` 行（未另跑 non-quiet 生成；从 part00 实测 `define` 的 `@shim_p0_*` = 42 个）。
- manifest（ON）：
  - 8 行 part，functions 分别 1042/1041/1041/1042/1041/1041/1041/1042（全部 >0）
  - `split=8 functions=8331 bytes=162673229 max-bytes=20341728`
- `out/emulator-lift-gen.exe --verify-split out/aot --split 8`：exit 0
  - `lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=20341728 B)`
  - **max-part=20,341,728 B ≤ 20,971,520 B**（余量 629,792 B；8 份 functions>0）。
- `ctest --test-dir out -R '^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook)$' --output-on-failure`：3/3 Passed。
- `cmake --build out --target amayui-cli`：exit 0（8 个 part 均 `clang -c -O2 -flto` 生成 obj + 链接 `amayui-core.dll`/`amayui-cli.exe`；未跑 `-j1`/全量 test target）。
- 确定性：同一输入再跑一次 `emulator-lift-aot-generated`，manifest + 8 个 part 的 sha256 与第一次**全部相同**。
- boot-240（`LIFT_PROTO_DABI_STATS=1`，私有 appdata `.tmp/v13-wndproc/split8-boot240/appdata`）：
  - `run_exit=0`；`stop      : stopped @ eip=00498AE4（正常结局） — max-frames...`
  - `frames    : 240`；`table     : ... misses=0`
  - `region    : arena in_use=108595152 peak=108595152 surfaces=21 ...`
  - `proto-dabi: ... shim-shell=4905 shim-shell-esp-bad=0 ... sync-call=0 sync-call-ok=0 sync-call-stop=0`
  - `proto-dabi-handoff: hook=0 dyn=23861 ... total=23861`
  - 指纹符合要求，判据未改弱。
- 生成期自检（可选）：**未做**；以 `--verify-split` + `clang -c` 编译兜底。
- 合成 manifest 一次性核对 `-` 分支（`.tmp/v13-wndproc/split8/verify-synthetic`）：
  - 空份 `- -`（functions=0）⇒ `--verify-split` exit 0；
  - 空份写 `0x00000000 0x00000000` ⇒ exit 1，报 `manifest part 1: functions=0 requires first-root and last-root to be '-' ...`。

## 4. OFF / split=8 还原与验证

- 配置：`-DLIFT_AOT_PROTO_DABI=` / `_FILE=` / `_SKIP=OFF` / `_SPLIT=8`（cache 实测 4 项符合）；清掉旧 split=1 `lift_aot.ll/.obj` 与旧 split 产物后重建。
- `cmake --build out --target amayui-cli`：exit 0（OFF 8 个 part 重编 + 链接）。
- `out/emulator-lift-gen.exe --verify-split out/aot --split 8`：exit 0
  - `lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=19279084 B)`
  - `split=8 functions=8331 bytes=139166331 max-bytes=19279084`；`lift_aot.ll` 不存在，8 个 part `.ll`/`.obj`。
- 注释改动后重跑生成，OFF 产物 sha256 与改动前一致。

## 5. 纯测试

- `node --test tools/test/tail-handoff.test.mjs`：**8/8 pass，exit 0**（改后）。
  - 未跑其它纯测试 / 全量 pnpm test / 全量 ctest。

## 6. OFF 字节对照（差异报告，未改文件）

- 与 main 现成基线 `E:\Projects\amayui-re\apps\emulator-lift\out\aot\{lift_aot.split.txt, lift_aot.part00..07.ll}` 比较：**9 个文件 sha256 全部不同**。
- 差异不是本改动可直接归因的“同输入”差异：main 基线明显来自不同输入/旧生成器：
  - main `out/aot/lift_pin.h`：`LIFT_AOT_PIN_FUNCTIONS 10510u`；dev：`8331u`（两边 `aot/closure.txt` 同为 1355 行且内容一致，CMake 相关 `LIFT_AOT_*` 选项也一致）。
  - main part00 头 S7 统计：`宿主ret=5354 ... tail call 站点合计=5962`、`resume-tail sites=899`、`edge-tail sites=519`；dev：`宿主ret=5550 ... 合计=3376`、`resume-tail sites=102`、`edge-tail sites=193`。
  - main 产物 mtime 2026-12-14 10:19；manifest `functions=10510`，dev `functions=8331`，分桶首末根也不同。
  - 未修改 main/dev 任何文件去“对齐”该基线；按任务要求先报告差异。
- 代码侧 OFF 门控：新逻辑全在 `split>1 && !eff_selected.empty()`；OFF（无 proto-dabi 选中）走原分桶/原 `@lift_cc_` declare 拼装；`@shim_p0_*` 外部化只在 split>1 的 support-only 实例；manifest 注释条件只在 `proto_dabi_specialized != 0` 时改。若父级需要同环境 OFF 字节基线，请用当前 HEAD 生成器重跑 main 侧基线后再比。

## 7. 未做 / 后续

- 未 commit / push / amend（按任务留给父级）。
- 未实现可选生成期“定义 ∪ declare 覆盖”自检（clang/opt 兜底；`opt` 在 win32 当前 cache 为 NOTFOUND，`lift-aot-ir-verify` 未跑）。
- 未跑非 quiet 生成以抓 `[shim-shell] slots=` 行；未跑全量 ctest / pnpm test / mutation（并按要求未新增 CTest/mutation 条目）。
- main 侧文档（如 `docs/03-emulator/aot-function-abi-design.md` 旧“选中 D 分量都在 part0”口径）未在 dev 改，留待合并后在 main 更新。
- 失败/中止：无（生成/verify/ctest/编译/boot/纯测试均绿；仅 OFF 与 main 基线差异已如实报告）。

## 8. 复审后收尾（change-review `approve with changes`；同日追加）

### 8.1 必须改的 3 处注释/文案（只改注释，不改行为）
- `apps/emulator-lift/src/gen/lift_iat.h:126`：`①/⑤` → `①/④`（不是 stdcall、且写 guest 内存）。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:1822-1826`（`shimShellName` 上方）：改为 split=1 保持同份 / `define internal`；split>1 只在 support 份（part0）定义一次、外部 linkage、其它份按引用 declare。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:10308-10309`（`emitProtoSupport` 头注）：改为 split=1 嵌在首个 selected 分量 chunk；split>1 由 `emitModuleSplit` 单独发到 part0（body 之前），其它份只发最小 header/declare。
- `tools/test/tail-handoff.test.mjs`：`declare void @lift_proto_handoff` 计数收紧为 `=== 2`；S2 补 `defined.insert("g_"+hx/_s/lift_old_/lookup_entry/present)` 与 `closure_mode` 类型门控断言。
- 未改功能代码行为；`lift_iat.h` 的 C1 槽集合未动（仅注释）。

### 8.2 重建 / 纯测试 / 空白检查
- `cmake --build out --target emulator-lift-gen`（dev 保持 OFF/split=8，默认并行）：exit 0（17 步，`lift_iat.cpp` 等 lift-build + 重链生成器）。log：`split8/followup-rebuild-gen.log`。
- `node --test tools/test/tail-handoff.test.mjs`：8/8 pass，exit 0。
- `git diff --check`：无输出，exit 0。
- dev `out/CMakeCache.txt` 仍为 `PROTO_DABI=空 / _FILE=空 / _SKIP=OFF / _SPLIT=8`；未在 dev out 跑 ON build/clang/link，未重跑 boot-240。

### 8.3 ON / split=8 独立复现（不翻转 dev out；用现成生成器写到 main `.tmp`）
- 命令取自 dev `out/build.ninja` 的生成行，把 `--out-dir/--pin/--table` 指向 `E:\Projects\amayui-re\.tmp\v13-wndproc\split8\on-repro`，并加 ON 参数 `--proto-dabi-file E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt --proto-dabi-skip-unsupported`（其余 `--closure-gate --split 8 --split-prefix lift_aot --ir-target-* --intrinsics --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct --devirt-jmptab --quiet` 与产品命令一致）。
- 生成 exit 0；`split8/on-repro-gen.log`：
  - `proto-dabi: specialized=807 skipped=525 of 1332`
  - `skip 0x4B92F0 ... call site 0x4B967B matches no migrated shape ... @ 0x004B967B`（log :269）
  - `skip 0x4B99B7 ... call site 0x4B9A17 matches no migrated shape ... @ 0x004B9A17`（log :270）
  - `proto-dabi-handoff-sites: hook=0 dyn=335 ... total=335`；`proto-dabi-tail: candidates-droot=13 ... transferred-droot=13 ... candidates-uref=89 ... transferred-uref=89`
  - `lift-gen --check: roots=1332 soft-roots=7132(...) blocks=74664 tables=70 passes=2 out-of-text=0 undecodable=0 order=ok entry=present => PASS`（log :529）
- `out/emulator-lift-gen.exe --verify-split on-repro --split 8`：exit 0
  - `lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=20341728 B)`（`split8/on-repro-verify-split.log`）
- manifest：8 份 functions = 1042/1041/1041/1042/1041/1041/1041/1042（Σ=8331），`split=8 functions=8331 bytes=162673229 max-bytes=20341728`，第三行为新 LPT/support 注释。
- 确定性：第二次生成到 `split8/on-repro-run2`，manifest + 8 part 的 sha256 与 `on-repro` **逐项相同**（`determinism_same=True`；两次哈希分别落盘 `split8/on-repro-sha.txt` / `on-repro-sha-run2.txt`，复比 `run2_matches_run1=True`）。
- ON part00 `define @shim_p0_*` 实测 **42** 个（填充复审 `<待核>`）。
- ON split=1 对照（同 generator、同 ON 输入，仅改 `--split 1 --out` 到 `split8/on-repro-split1/lift_aot.ll`，exit 0）：
  - 全部 `define ... @name(` 名字集合：split1=10798、split8 并集=10798，**集合相同**（无单侧独有）。
  - `define i32 @lift_cc_*` 集合：split1=8331、split8 并集=8331，**集合相同**。
  - log：`split8/on-repro-split1-gen.log`（同样 specialized=807/525、`--check => PASS`）。
