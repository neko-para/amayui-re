# U→D gate 实现报告（D-ABI，渐进启用前提）

- 起始树：`main` 干净，实际 HEAD = `eb8301f1`（任务书写的是 `fb4bdc50`；工作树无改动，`eb8301f1` 是其后一条派发环快照提交）。
- 提交：`9edc7aef feat(lift): gate U in-frame calls into D roots through the U body`（只含两个产品文件；提交后 `git status` 空）。
- ⛔ 未跑 ON 全闭包 / A/B / 墙钟 / 成本 / 全量 ctest / pnpm test。

## 改动（文件:符号）

`apps/emulator-lift/src/gen/lift_gen_emit.cpp`：

1. `FnEmit::FnEmit`（2118）：`has_old_body_` 由
   `dabi_ && dabi_closure_ && comp_.entries.size() > 1`
   放宽为 `dabi_ && dabi_closure_` ⇒ 闭包档里**每个** D 分量都有 `@lift_old_<root>`（单 entry 也有）。
2. `emitBodies`（11068）：old-body 发射条件由 `closure_comp && comp.entries.size() > 1` 改为 `if (closure_comp)`，与上一条同源。
3. 新增 `FnEmit::uCallCallee(owner_root, target)`（声明 2586，定义 4506）：
   - 判据 `d_root = target == owner_root && ir_target_.proto_dabi_eas.count(owner_root) != 0`；
   - U 分量（`!dabi_`）且 `d_root` 且 `ir_target_.proto_dabi_closure` ⇒ 返回 `lift_old_<owner_root>`；
   - 否则若仍是 `lift_cc_<root>`（非闭包无 U 体，或有人把 gate 改回）⇒ `fail("proto-dabi gate: U in-frame call/tail call to D root 0x… would enter the D body (@lift_cc_ + pd_go)")`，返回 `lift_cc_gate_bad`。
   - ⚠ 这里必须用**全局** `ir_target_.proto_dabi_closure`，不能用本分量的 `dabi_closure_`（U 分量 / old body 的 `dabi_` 为 false，后者恒 false；实测若误用会让 gate 永远走 fail）。
4. `FnEmit::emitCall`（5801）与 `FnEmit::emitTailCallTo`（5159）的 call/tail-call 目标符号改由 `uCallCallee` 决定（不再直接 `genFunctionName`）。非 root 入口不改道（`lift_cc_` 的 `pd_old` 落 U 体）；`emitCall` 的 `dabi_` 早退到 `emitProtoCall` 未动；D→D 的 `@g_<EA>_s` 与 D→U 的 HANDOFF 未动。
5. `tools/test/lift-ud-gate.test.mjs`（新增，纯文本源码形态守卫，2 个 test）：见下。

**调用点枚举**：全 `rg` 后 `call/tail call i32 @lift_cc_` 的发射点只有两处：`emitCall` 的静态目标分支与 `emitTailCallTo`。其余 `genFunctionName` 用法只是函数定义名 / wrapper 定义 / defined 集合；`emitProtoCall` 的 `call %g_<EA>_out @g_<EA>_s` 是 D→D，未触碰。没有第三处。

## 不变量如何被守住（为什么能红）

父级裁定的不变量：in-frame 的 U→D 调用必须执行 callee 的 U 体；只有 trampoline 派发（派发表 root entry → `lift_cc` 的 `pd_go`）才允许进 D 体。

- **主判据 = 生成期 `fail()`**：U 分量里若仍要发 `@lift_cc_<D-root>`，`uCallCallee` 点名 EA 并 `failed_ = true`（lift-gen 退出 1，不会静默进 D 体）。改回 gate（删闭包改道 / 换成只看 `entries.size()>1` / 删 U 体）时，要么这里直接硬错，要么静态测试红。
- **静态守卫（能红，已实测）**：`node --test tools/test/lift-ud-gate.test.mjs` 检查
  ① `has_old_body_` 与 old-body 发射循环都覆盖闭包内所有 D 分量（不再有 `entries.size() > 1` 收窄）；
  ② `uCallCallee` 有 `!dabi_` + `target == owner_root` + D 选择集 + **全局** `ir_target_.proto_dabi_closure` + `lift_old_` + `lift_cc_` fail 自检；
  ③ `emitCall` / `emitTailCallTo` 必须走 `uCallCallee`，不许直接发 `genFunctionName`。
- **红读数**：
  - 把源码恢复到本单一前（`git apply -R`）后跑该测试：**exit 1**（两个 test 都红；见 `.tmp/ud-gate/guard-red.txt`）。
  - 对最终源码做定向破坏：把 `uCallCallee` 的 `ir_target_.proto_dabi_closure` 改回成员 `dabi_closure_` ⇒ 测试 **exit 1**（目标断言红；见 `.tmp/ud-gate/guard-red-final.txt`），随后还原并复测 2/2 pass。
- **诚实边界**：夹具 `.tmp/ud-gate/after-rep_stosd.ll` 的两个 root 都是 D 分量且彼此没有调用 ⇒ 没有 U→D 站点，**生成物形状本单看不到 `fail()` 路径**；所以按任务书的失败分支采用“发射器 `fail()` + 静态源码测试”，没有硬造 U→D 夹具。守卫是源码形态（按标识符/字面量），换写法能绕过——那是一次显式改写，不是静默回归。

## 改前 / 改后夹具 `.ll` 形状读数

夹具 = `tests/ir/roots_rep.txt` 的合成 PE，`lift-proto-rep-lifted`，`--proto-dabi 0x401000,0x401100`（两个 root 都是 D 分量；**没有 U→D 调用点**）。
改前取自把源码临时恢复到 HEAD（`git apply -R`）后重新生成；改后取自最终源码重新生成。两份保存在 `.tmp/ud-gate/before-rep_stosd.ll` / `after-rep_stosd.ll`。

| 读数 | 改前 | 改后 |
|---|---:|---:|
| `.ll` 总行数 | 1,253 | 1,376 (+123) |
| `define i32 @lift_old_` 定义数 | 0 | **2** |
| `define i32 @lift_cc_` 定义数 | 2 | 2 |
| `define %g_<EA>_out @g_<EA>_s`（D 体） | 2 | 2 |
| U 体函数数（`lift_cc_` U body + `lift_old_`） | 0 | 2 |
| U 分量里 `call i32 @lift_cc_<D root>` 次数 | 0 | **0** |
| U 分量里 `tail call i32 @lift_cc_<D root>` 次数 | 0 | **0** |
| wrapper 的 `pd_old` / `pd_bad` 标签数 | 0 / 2 | 2 / 0 |

说明：夹具里 U→D 调用次数改前改后都是 0（无此站点）；本单在夹具上可观察到的变化是单 entry D 分量补出 `@lift_old_401000` / `@lift_old_401100`（wrapper 由 `pd_bad` 改为 `pd_old`），即“U 体补全”落地。

## 回归读数（只跑具名的）

- `cmake --build out --target emulator-lift-gen lift-proto-rep-lifted` ⇒ **rc 0**（增量；生成器重编 + 夹具 .ll/.obj 重生成）。
- `cmake --build out --target lift-proto-dabi lift-seh-boundary lift-sync-call lift-shim-outcome` ⇒ **rc 0**（`ninja: no work to do`）。
- `ctest --test-dir out -R '^(proto-rep-lifted|proto-dabi|seh-boundary|sync-call|lift-shim-outcome)$' --output-on-failure` ⇒ **5/5 passed**（test #14 seh-boundary、#23 proto-dabi、#24 sync-call、#114 proto-rep-lifted、#127 lift-shim-outcome；用时约 0.35 s）。
- `node --test tools/test/lift-ud-gate.test.mjs` ⇒ **2/2 pass**（红读数见上一节）。
- 未编 `amayui-cli`：改动只在生成器，且当前 out 配置 `LIFT_AOT_PROTO_DABI` / `_FILE` 为空（OFF）；任务书说按需，这轮不需要。

## 规模估计（⛔ 没有跑 ON 构建，只读旧 ON 快照数行）

来源：只读 `.tmp/v13-full/split1/lift_aot.ll`（既往全闭包 ON 生成物，约 177 MiB / 185 MB；本单不改它），读到的静态数：

- 全文件 5,123,233 行 / 185,475,417 字节；
- D 体 `define %g_*_out @g_*_s` = **2,635** 个（当前实际 specialization 数）；
- 现有 `define i32 @lift_old_` = **460** 个（只有多 entry 的 D 分量）；⇒ 本单要新增约 **2,175** 个 old body；
- 现有 old body 平均 **383.8 行 / 12,820 B**；非 wrapper 的 U `lift_cc_` 体平均 **467.7 行 / 16,472 B**（可作为单 entry D 分量 U 体的粗略上界参照）。

⇒ 预计 `.ll` 源码增加 **约 0.83–1.02 M 行（+16%–20%）**、**约 27.9–35.8 MB（+15%–19%）**。实际增量会因单 entry D 分量通常小于多 entry old body 而偏向区间下界；`.o`/最终二进制与编译时间会随之增加，但本单⛔没有用 ON 构建去测。代价是“每个 D 分量多一份 U body”的简单做法的结构性成本。

## 风险与后续

1. **第 5 条静态核对结论**：在 `.tmp/v13-full/split1/lift_aot.ll` 的 `@g_4E6DB8_s`（4223764 起）里，HANDOFF 出口的 `%st+12`（槽 3 = EBX，`x86.h` 的 `r[0..7]` 顺序 EAX ECX EDX EBX …）写的是
   `%t16 = extractvalue %g_4E6DB8_in %ins, 3`（4223770）→ `store i32 %t16, ptr %t17`（4223796），即它的 **live-in 值，不是 0**。
   ⇒ “未动过的 callee-saved 槽写 0”在这个函数/这份快照里**没有观察到**；第 5 条怀疑的这条真 bug 不能以该形状主张。仍要注意：D 体的 HANDOFF 无条件写回全部 9 槽，是在写 callee 的入口快照（来自 caller 调用前的 canonical），不是在“保留 U caller 的 in-frame 现场”；U caller 的 SSA/cache 值若在调用前没有落到 canonical，就会被这份快照替换。事故里的 `ebx=0` 若来自调用前 canonical，归因应另查 U caller 的落盘 / 调用点（本单按裁决只加 gate，未改该写回语义）。
2. **非闭包 single-root**：`uCallCallee` 在 `ir_target_.proto_dabi_closure == false` 且存在 U→D root 调用时选择**点名 fail**（不生成会进 D 体的 IR），没有为 single-root 补 `@lift_old_`（任务书只要求放宽闭包档）。若以后 single-root 也要支持 U 调用者，必须同样在非闭包发 old body，否则会有新的硬失败面。
3. **pd_old / 非 root 语义**：单 entry D 分量的 old body 里 `switch i32 %ea` 只含 root entry，非 root EA 落 `bad` trap——与改前 `pd_bad` trap 同为响亮失败，没有把非 root 入口放宽成可执行语义。多 entry 分量的既有 `pd_old` 路径不变；`emitBodies` 只为闭包内被选中的 D 分量补 old body。
4. **规模成本**：本单采用“全闭包每个 D 分量都补 U body”的简单判据，代价见上。可选的更小判据是“`comp.entries.size() > 1` 或 存在 U 分量对它的 in-frame call/tail-call root 调用”，但要在发射前做全局调用点扫描/不动点（且 old body 自身也可能引用别的 D root），本单没有实现；若 ON 产物/编译时间成为问题，再按该判据收窄。
5. **U→D 的判定范围**：只改 `emitCall` 静态目标与 `emitTailCallTo`；trampoline 的 `ret i32 <EA>` 派发（→ `lift_cc` 的 `pd_go`）仍按设计允许进 D 体；D→D / D→U 路径未动。夹具没有 U→D 站点 ⇒ 生成物形状用例覆盖不到 `fail()` 路径，这是已声明的守卫边界。

## 没做

- ⛔ 没跑 ON 全闭包生成、没跑 A/B、没测墙钟/成本、没跑全量 ctest / `pnpm test`。
- ⛔ 没改需求树 / docs / `AGENTS.md` / `out-user/`；没有 `git add` `.tmp/ud-gate/*` 或任何构建产物。
- 没有加 `tools/mutate-check.mjs` 条目（按 AGENTS §5.3 默认不加；本单的红已用定向破坏和改前源码实测，见上）。
- 没有做第 5 条之外的全闭包运行时验证（本单明确不跑 ON）。
- 没有实现“按确有 U 调用者才补 U 体”的收窄判据（见风险 4）。
