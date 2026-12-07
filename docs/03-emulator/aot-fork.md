# AOT fork（`lift-gen --fork`，P1 原型）

> **一句话**：`aot/fork.txt` 声明"从现有单元派生一个副本 + 把副本里的某个块换成宿主 shim 调用"，
> `lift-gen` 在**构建期**把它做成一个普通单元：副本根进 switch / 派发表 / pin，被替换块的块体
> 换成 `call i32 @<shim>(ptr %st, ptr %mem, i32 <块首 EA>)`，后继仍按原块尾走。
>
> **状态**：P1 = 机制原型（1 个源 / 1 个块）。⛔ 尚未接 `0x204` 文字链路（P2）。落点与残余风险见
> `.tmp/plugin-script-opcode/text-fork-feasibility.md` §3.2 / §3.4 / §5。

## 1. 口径（为什么是"构建期复制 + 块替换"）

- AOT 臂只执行两样东西：**IR** 与 **shim**（`AGENTS.md` §12.8 第 1 条）。fork 的副本由**同一份
  PE 字节**重新发射（`GenComponent` 的块 / 指令整体复制），所以它仍是 IR；被替换块调用的宿主函数
  是 shim（第 2 条允许的第二来源）。⛔ 没有"运行时把汇编写进代码洞"这条路（那份字节不会被 lift，
  也不在派发表里）。
- 副本 EA **不是运行期字面量**：它写在入库清单里、由生成器校验范围，并且**进 `lift_table.inc`**
  ——AOT 臂的 EA→函数映射只有这一份（`aot_dispatch.h`）。⛔ 不放进导入桩页：桩页 EA 两臂都当
  shim 处理，混在一起会变成两条互相遮蔽的识别路径。

## 2. 清单语法（`apps/emulator-lift/aot/fork.txt`，入库件）

```text
# `#` 起注释；字段以空白分隔
clone dst=0x<8 hex> src=0x<8 hex>                  # 派生副本：src = 源单元根，dst = 副本根
block dst=0x<8 hex> at=0x<8 hex> -> shim=<name>   # 副本里 `at` 块 → 宿主 shim（C 标识符）
```

- `dst` 必须落在保留段 `[0x7FFEF000, 0x7FFF0000)`（`GuestLayout` 里唯一没被 TEB / argv / 桩页
  用掉的 4 KiB 空档），整份副本（每个块首）都要落在段内。
- 清单为空（只有注释）⇒ 0 个副本 ⇒ 产物与不带 `--fork` **逐字节相同**。

## 3. 失败模式（全部 exit 2，点名 EA / 行）

| 情形 | 报错点 |
|---|---|
| `src` 不是本模块已发射单元的根 | "is not an emitted unit root in this module" |
| `dst` 不在保留段 / 整份副本越界 | "outside the fork reserved range" |
| `dst` 与已有单元根 / 块首 / 其它副本冲突 | "collides with an existing unit root" / "already a block start" |
| `dst` 在可执行节或桩页 | "is inside an executable section" / "inside the import stub page" |
| `block at=` 不是源单元的块首 | "is not a block start of the source unit" |
| 被替换块块尾是 `call` / `ret` / 间接 `jmp` | "ends in a non-static-jmp control transfer" |
| 未知指令 / 坏 hex / 坏 shim 名 / 重复 `dst=` | 行号 + 具体字段 |

## 4. 发射形状（`lift_gen_emit.cpp` 的 `emitBlock` + `GenBlock::replace_shim`）

被替换块：

```llvm
bb_<块首 EA>:
  ; 交状态给宿主：tick 结算 + flags 非 Poison 位物化 + GPR 缓存**无条件**写回 %st
  call i32 @<shim>(ptr %st, ptr %mem, i32 <块首 EA>)
  ; 原块尾：静态 jmp ⇒ 原来的边（单元内 = br，跨单元 = ret i32）；顺序落空 ⇒ 原来的下一条
```

- **为什么 GPR 要无条件写回**：`--gpr-ssa` 的 seed 是 clean（前驱的 store 可能按 SSA 被跳过）⇒
  只做 `flushRegs()` 的 dirty-only 会把"只在寄存器缓存里"的值漏给宿主。宿主调用是一个完整观察点。
  调用之后 `invalidateRegs()` + flags 回 `FromBase`：shim 拥有该块的副作用。
- **为什么只许静态 `jmp` / 顺序落空**：`call` / `ret` / 间接 `jmp` 的后继是运行期才知道的，换块会把
  返回地址 / 栈状态的所有权拆成两半。
- 代价（读数）：一次宿主调用 + 调用点前最多 8 条 `%st` store（只有被 seed 的槽才真有 store）。

## 5. 读数（2026-12-08 / win32 / `windows-x64` = RelWithDebInfo / shape split8-O2-lto-abi）

- 原型清单：`src=0x00409FF0`（纯指针链，无 call / 无 import，闭包里是根），`dst=0x7FFEF100`，
  替换块 `at=0x0040A00B`（一条 `jmp short 0x40A010` 的单指令块）→ 副本块首 `0x7FFEF11B`。
- 夹具（`ctest -R '^lift-fork-clone$'`，生成物端到端）：
  ```
  [fork] copy=0x7FFEF100 ran; shim hits=1 last-block=0x7FFEF11B (source block 0x0040A00B was never
  dispatched); stop=0x00401234; guest [0x00600100]=0x00600400
  lift-fork-clone: 14 checks, 0 failures
  ```
- **IR diff 只出现在被替换块**（把副本的 EA 按 `dst-src` 平移回源 EA 后逐行 diff）。生成（夹具口径）：
  ```powershell
  out\emulator-lift-gen.exe --exe <AGE.EXE> --roots tests\ir\fork_roots.txt --fork aot\fork.txt `
    --out out\forkclone-manual\lift_aot.ll --no-close-calls --no-close-stores --no-close-data --no-close-jmptab --no-s7
  ```
  然后把 `define i32 @lift_cc_7FFEF100` 的 body 里每个副本 EA（`bb_7FFEF1xx` 与十进制常量）按
  `dst-src` 换回源 EA，与 `define i32 @lift_cc_409FF0` 的 body 做 `Compare-Object`。
  读数：**`DIFF_LINES=1`**，唯一一行是
  `call i32 @lift_fork_probe(ptr %st, ptr %mem, i32 <源块首 0x40A00B>)`；其余 408 行（块标签 /
  分支边 / tick / `%st` store）逐行相同。
- 产品形状（同一份清单，`--split 8 --gpr-ssa --gpr-ssa-join --intrinsics`）：
  `PIN_ROOTS=3277`（= `closure.txt` 行数，副本不计入 roots）、`PIN_ENTRIES=35225`、
  `PIN_FUNCTIONS=10980`（比不带 `--fork` 多 1 = 副本）；`lift_table.inc` 含
  `LIFT_AOT_ENTRY(0x7FFEF100u, lift_cc_7FFEF100)`。
- 构建 / 形状（2026-12-08 / win32）：
  `cmake --build --preset windows-x64 --target amayui-cli` **exit 0**（8 份 `.ll` →
  `clang -c -O2 -flto` → `amayui-core.dll` LTO 链接；shape 仍是 `split8-O2-lto-abi`）；
  `emulator-lift-gen --verify-split out/aot --split 8` ⇒
  `OK (LIFT_AOT_SPLIT=8; sum-functions=10980; max-part=18342076 B)`；
  `--verify-ir-target ...` ⇒ `OK (parts=8; defines=10980)`；
  `ctest -R '^(lift-fork-clone|lift-intrinsics|lift-aot-split-manifest|lift-aot-ir-target-attrs)$'`
  ⇒ 4/4 passed。
- 副本在被替换块之前有 3 条 `%st` store（EAX/ECX/EDX）—— 那是 region-SSA 把前驱的 clean 值
  seed 进来的槽；第 4 节那条"无条件写回"就是为它们存在的。

## 6. P1 的边界 / P2 的必答题

1. **没接 `0x204`**：本轮只证明机制。4 个 EA 的清单（`0x423390` / `0x456710` / `0x46F2D0` /
   `0x471180`）与"两处解码区"的边界见可行性报告 §3.2 / §5-1。
2. **副本 EA 的最终来源**：现在由清单在保留段里声明（生成器校验 + 进派发表）。解释器臂没有那段
   字节 ⇒ 副本只在 AOT 臂可派发（⛔ 不是运行期字面量，但也不是"两臂都能执行"）。P2 必须二选一：
   （a）走 `addRuntime` / `ShimRegistry` 的发号（桩页 EA），或（b）给副本 EA 提交一段真的
   "宿主桩字节"并让解释器的 `BlockCache` 能解到它 —— 在那之前，任何"只有解释器认得"的副本
   都会在 AOT 上静默停。
3. **只支持块尾 = 静态 `jmp` / 顺序落空**：解开 `call` / `ret` / 间接 `jmp` 需要把"返回地址 /
   续延"的所有权也搬进 shim（即 §12.8 第 2 条那种"shim 回调续延"），那是 P2 的设计面。
4. **shim 返回值被忽略**：P2 若要让 shim 决定"下一块"（例如按 UTF-8 解码推进后选下一条边），
   需要把返回值接进后继判据（一个新形态，不是本原型的扩展）。
5. **字体面（charset / `FontFace::Std`）不在本轮**：见可行性报告 §3.3 / P0。
