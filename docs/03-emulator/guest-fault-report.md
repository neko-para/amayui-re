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

## 4. 2026-11-30 的案例（2026-12-02 复核）

- 现象：`0xC0000005 READ 4 @ fault ea 0xAAB9437C`（未登记区，堆与栈之间）；`eip=0x422D0C`（block `lift_cc_00422D0C`）。
- 最可能的 faulting 指令：`0x41C062 mov eax,[edx]`（`sub_41BF50` 取脚本操作数，case 12 = 操作数类型 `0xC` local-ptr；`edx` 来自 `0x41C05F mov edx,[eax+edx*4]`，即池里那一格）。
- 调用链：`0x41284A`（opcode 派发）→ 槽 505（`0x416A1A` 写 `[engine+0xA5880]`，`0xA5880−0xA509C = 4×505`）→ `sub_422CB0` → `0x422D0C` 块 → `0x422D10 call sub_41BF50(engine,1)`（返回点 `0x422D15`）。
- **2026-12-02 复核**（两次新现场：ALLMAP `pos=0x48A4` / opcode `0x1F9`；FELLOW `pos=0xAC50` / opcode `0x5A`）：
  - ①（池槽被 guest 写成野地址）方向对，但**写者已定位**：两次都是 `0x61 lookup-array`（`sub_42CB00` →
    `sub_418CC0` case 12）刚把 `pool[op1] = 取址(op2) + 4×读整(op3)` 写进该格，紧接着 `0x41C062
    mov eax,[edx]` 解引用 ⇒ 不是"随便被写坏"，而是 `lookup-array` 的**下标是野值**。
  - ②（颜色假设）**不支持**：池值是 `lookup-array` 算出的元素地址；`0xAA_B9_43_7C` 的 ARGB 只是 32 位
    地址高字节的巧合；两个 `.BIN` 里也搜不到这三个 dword。
  - **池基址每次运行随机**：`sub_414AC0` 用 `_rand()%30` 选 `lpAddress = (0x30 + rand%30) << 24`，
    `VirtualAlloc(MEM_RESERVE|MEM_COMMIT)`；`_srand(timeGetTime()/100)` ⇒ `fault ea` 每次可变，
    **不能**用"两次 fault ea 相同/不同"判"同一 bug"。
  - **模型缺陷（已修，`483d418`）**：`shimVirtualAlloc` 的显式 `MEM_RESERVE` 只查 guest 的 `vaRanges`，
    `commitZeroedUncommitted` 对已提交页直接成功 ⇒ 引擎随机槽 `0x30..0x37`（8/30）落在 arena
    `0x28000000..0x38000000` 时会**别名** arena，表值可被写坏。现在显式 RESERVE 碰到任何已提交页 ⇒
    `ERROR_INVALID_ADDRESS(487)`；引擎的 `_rand` 重试循环（`.lst loc_4151D2`）负责换槽。
  - **越界本身**：`0x61` 不检查越界，`RES-ARRAY-LOOKUP-OOB` 已把"越界后的后果"明确舍弃（依赖宿主布局）；
    对未提交页的 fault 是诊断护栏，不是"真机也会崩"。⛔ 不给 `0x41C062` 加"读不到就跳过"的兜底。
  - **地址值不是可观察语义**：Win32 只承诺有效 / 对齐 / 已提交；本仓的固定堆/bump 只是模型选择，
    ⛔ 不能据此推断真机地址（`address-space.md` §4.1）。
- 不是 M1/M2′/M4 的回归：该链零 shim、`eip` 不在桩页；`defects.md`/`observations.md` 无同 EA/同形状记录。
- 下一步：若修后仍复现，保留 `[engine+0x5D800]`（池基址）、`取址(op2)`、`读整(op3)` 三个现场值，
  判"下标从哪来"（guest 数据 / 更早分叉），而不是再猜地址。

## 5. 待核

- 帧记录里的 `+0x14` / `+0x2C` / `+0x60` 与"池格 = 基址 + 4×idx"是从 `.lst` + IR 推断的。2026-12-02 的两次现场已按
  `record+0x2C`（base）/ `+0x14`（count）解出 `local pool`，与 `LIFT_FAULT_DUMP` 的读法一致；`+0x60` 仍未独立核。
- `esi = 8*arg`、`[pc]` 是当前 opcode：两次现场（`esi=8/0x10`、`[pc+8*arg-4]=0xC`）与推断一致；仍属现场推断，不是逐指令取证。
- 保存格式的 `c3`（全局整型引用池）raw 写整型池地址，而池基址随机 ⇒ 跨运行可移植性未收口；
  见 `65-save.md` 与 `audit.json` 的 `RES-ARRAY-ADDR-LAYOUT`。⛔ 不要据此改 `0x61`。
