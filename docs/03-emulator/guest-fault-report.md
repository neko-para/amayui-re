# guest memory fault 报告：字段口径与追加现场

> 面向"换设备继续查"的自包含记录。相关：`memory.h` 的 `FaultHook`、`fault_state.cpp`、`runtime/fault_diag.*`。
> 示例读数来自 2026-11-30 的一次真实崩溃（未修，见 §4）。

## 1. 旧报告（一直有，逐字不变）

```text
=== guest memory fault ===
  why / access / region(ea) / fault ea / eip / block / regs / guest stack / ebp chain
```

读法（容易读错的三条）：

1. **`fault ea` 才是本次**；`access` 与 `region(ea)` 是**陈旧**的 `g_access`（lifted 访存不更新它），只能当旁证。
2. `eip` 是**块 EA**（AOT 不逐条更新 eip）；`block` 是最近派发块。fault 可能落在块内几条之后。
3. `regs` 是**最后一次 flush（派发时）的快照**，不是 faulting 指令的操作数。

## 2. 追加现场（2026-11-30 起，`7898d1f`）

只在 fault 路径打印（正常跑零输出、零稳态成本），追加在旧报告之后：

| 段 | 内容 | 来源 |
|---|---|---|
| `host ctx:` | `Rip/Rsp/Rax…Rbp`，标注「宿主寄存器；AOT 下可能正是 guest 活寄存器，也可能被复用」 | Windows VEH 的 `ContextRecord`；POSIX 信号上下文未接 |
| `script:` | 脚本名 / `script_id` / 当前帧槽 / `pos` / `engine` | 复用控制层 `sample` 的读法（名字走零分配 ASCII 直拷） |
| `pool:` | local-ptr 池的非零项 `idx, value`，`value == fault ea` 标 `<- fault`；槽号可推时单打一行 | 帧记录 +0x2C 指向的池 |

代码：`src/runtime/fault_diag.{h,cpp}` + `fault_diag_seed.cpp`（core 侧）；纯格式化函数 `printFaultDiag` 由 `tests/fault_diag.cpp`（CTest `fault-diag`，56 checks）用合成数据驱动。

**⛔ 三条硬口径**：fault 路径零分配；每次 guest 读先 `committed()`（不许二次 fault）；旧行不改。

## 3. 下一次触发怎么读

1. 先看 `fault ea` 与 `host ctx` 的 `Rdx/Rax/Rcx`，确认解引用指令的操作数（例：`mov eax,[edx]` ⇒ `edx` 就是 fault ea）。
2. 看 `script: pos` —— 定位到脚本位置；看 `pool:` 里被标 `<- fault` 的槽号与邻居值。
3. 若池段明显不像池（指向代码段 / 全零），是 §5 的偏移推断错了，不是崩溃变了；用 `LIFT_FAULT_DUMP='<record+0x2C>:*4:16'` 对一次。

## 4. 2026-11-30 的案例（未修）

- 现象：`0xC0000005 READ 4 @ fault ea 0xAAB9437C`（未登记区，堆与栈之间）；`eip=0x422D0C`（block `lift_cc_00422D0C`）。
- 最可能的 faulting 指令：`0x41C062 mov eax,[edx]`（`sub_41BF50` 取脚本操作数，case 12 = 操作数类型 `0xC` local-ptr；`edx` 来自 `0x41C05F mov edx,[eax+edx*4]`，即池里那一格）。
- 调用链：`0x41284A`（opcode 派发）→ 槽 505（`0x416A1A` 写 `[engine+0xA5880]`，`0xA5880−0xA509C = 4×505`）→ `sub_422CB0` → `0x422D0C` 块 → `0x422D10 call sub_41BF50(engine,1)`（返回点 `0x422D15`）。
- 两个假设：① 本地指针槽被 guest 运行期写成野地址（帧池装载时清零 ⇒ 非零必是 guest 写的；`sub_4189B0` 是 `&pool[idx]` 赋值通道）；② 该值其实是颜色（`0xAA_B9_43_7C` 的 ARGB：α=0xAA），被当作 local-ptr 解引用 ⇒ 若成立，是操作数类型判错（脚本或语义 bug）。
- 不是 M1/M2′/M4 的回归：该链零 shim、`eip` 不在桩页；`defects.md`/`observations.md` 无同 EA/同形状记录。
- 下一步：等下一次触发的新报告（§2 的三段）；看池里 `<- fault` 槽的邻居与 `script pos`，判定是"写坏"还是"类型判错"。

## 5. 待核

- 帧记录里的 `+0x14` / `+0x2C` / `+0x60` 与"池格 = 基址 + 4×idx"是从 `.lst` + IR 推断的，**没有实测校验**；第一次拿到新报告时用 `LIFT_FAULT_DUMP` 对账。
- `esi = 8*arg`、`[pc]` 是当前 opcode 也属推断。
