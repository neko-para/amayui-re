# IAT 槽与 `call reg`：哪些调用能在生成期定死

> 面向"以后换设备继续做"的自包含记录：结论 + 判据 + 复现命令 + 落点。
> 相关：`perf-reign-move.md`（这轮性能工作的场景）、`lift_struct.h`（S7 结构化）、`aot-instruction-budget.md`（边界税口径）。

## 0. 一句话

`call [IAT 槽]` 的身份在 PE 导入表里是常量，可以生成期直呼 shim；`call reg` 里只有 **317 / 3,009**（10.5%）的寄存器值能证明来自 IAT 槽，其余 **97.4% 是 C++ 虚调用/接口调用**（函数指针先从对象/接口表装进 scratch），不能静态绑定。

## 1. IAT 静态事实（2026-11-29 取证）

- 被 pin 的 PE：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（拆壳重建；sha256 见 `aot/intrinsics.txt` 的 `pe-sha256`）。
- 重建 IAT 在 `.data`：**310 个槽，区间 `[0x51D000, 0x51D51C)`**（有 17 个空隙 dword）；`.idata:0x5C1024` 是遗留的原 IAT，**代码零引用**。
- 扫描 `.text` + `poly` 共 341,658 条指令：槽引用 `call` 1,450 / `mov` 135 / `jmp` 3，**写 0、取地址 0**；capstone 逐字节补扫 395,548 条 + 1,683 段折叠区（170,443 B）仍为 0。
- 间接改写：`VirtualProtect` 仅 1 处（`0x5009E6`，目标不是 IAT）；`VirtualAlloc/Free` 的 `lpAddress` 全为寄存器或 0；`WriteProcessMemory` 不在导入表；`GetProcAddress` 的 25 处返回值写全局，不写槽。
- ⇒ 在静态代码范围内，`call [槽]` 可以**零 guard** 走直呼；IAT 绑定（`ShimRegistry::bind` 写桩 EA）仍必须保留，因为代码里还有 202 处 `mov reg,[槽]` 读。

## 2. `call reg` 普查（2026-11-30）

全模块 `call reg` **3,009**：

| 类别 | 计数 | 说明 |
|---|---:|---|
| 来源 = `mov reg, <IAT 槽>` | **317** | 96 个函数、53 个导入；其中 127 个跨 join（40.1%），join 不丢事实（meet 后仍可证） |
| 其余 | **2,692** | 2,657 可达 + 35 个 CFG 缺口 |

2,692 的来源分布（同一份普查）：

| 来源 | 计数 |
|---|---:|
| `[reg]` / `[reg+disp]` 内存装载（vtable/接口槽 1,993 · 接口表指针在字段 445 · 双层 126 · 首字段 14 · 索引派发 3） | 2,621 |
| `call` 的返回值（`GetProcAddress` 12 · CRT `_decode_pointer` 12 · `DecodePointer` 3） | 27 |
| `mov reg,reg` 传递（源全是上面两类） | 3 |
| `[绝对全局]`（`0x4B9B88` 读 `dword_55E1C8`，该槽由 `GetProcAddress` 写） | 1 |
| `lea`（`0x405265/0x405278`，`InterlockedIncrement` 恒等） | 2 |
| 其它 / meet | 3 |
| CFG 缺口 | 35 |

**标准形态**：游戏代码一律先装 scratch 再 `call reg`——

```text
mov  r,  [obj]        ; 接口 / vtable 指针
mov  r2, [r+off]      ; 槽里的函数指针（edx 1,352 站 / eax 1,169 站）
call r2
```

旁证：非 IAT 的 `call <mem>` 全模块只有 28 条，9 条 `call [eax+off]` **全在 CRT/ATL 区**，游戏段 0 条。

**更正**：脚本 opcode 派发点 `0x41284A` 在本语料是 `mov edx,[esi+eax*4+0A509Ch]; call edx`（表查 + `call reg`），不是 `call [mem]`。

## 3. 收益（按 M2′/M4 之后的剩余单价 ≈26 ns/次）

| 类别 | 站点 | REIGN 帧 1604 | 整跑上界 |
|---|---:|---:|---:|
| `timeGetTime`（ClockMs） | 7（热站点 `0x412496` 占 99.996%） | **−24.8 ms（−2.1%）** | **−3.5 s（−7.8%）** |
| `PeekMessageA` | 4 | 0（热站点 `0x41237D` 是 `call [绝对槽]`，已被 B2′/M4 覆盖） | —— |
| 其它 shim | 306 | 调用占比 0.63% | ≈0.03 ms |

⇒ 机制通用，收益集中在 ClockMs 一条链；`call reg` 的其它 97% 只能做运行期缓存（`lookup` 已有 1-entry memo，边际很小）。

## 4. 落点（未实现；设计约束）

1. 独立一趟 **8 寄存器 must 格**：`mov r,[slot]` 置位；任何写 `r` 清位（覆盖 `mul/div/cdq/popad/rep/xchg`、8/16 位写）；`call` 清 `eax/ecx/edx`；块边界按前驱 meet；循环取不动点。
2. `GenStructure.import_call_sites`：站点 EA → (import idx, slot)。
3. `emitCall` 的间接分支在 `lift_dyn` **之前**识别，发 `@lift_shim_import`；再加三参闸门 `lift_shim_reg(idx, slot, expected)`（寄存器值 vs 槽值，不等回退）。
4. 整段回退 = **编译期** `-DLIFT_SHIM_IMPORT=OFF` + 重生成（`importGate` 编译期当 miss，返回槽值 /
   `regv`）；运行期 `--no-shim-import` 已删（记录项 6）。⚠ 别与 `lift-gen --no-shim-import` 混：
   那个是**生成期**参数（决定发不发 `@lift_shim_import`），两者不同层。先落"只统计不发射"的读数，
   判据 = **317 / 127**（C++ 侧允许 ≥，差值逐个解释）。
5. ⛔ **事实表不能挂 `structured`/`self_ok`**：250/317 个站点所在函数是 S7 降级，热函数 `0x412290` 是"调用图传染"降级（`self_ok=1`）。

## 5. 复现命令（自包含）

- 数 `call reg` 与 IAT 来源（对 `.lst`，不需要 IDA）：

```python
import re
lst = open(r'corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst', encoding='utf-8', errors='replace')
# 先收集 IAT 槽符号：`.data:0051D4xx timeGetTime dd ?` 这种定义行
iat = {}
for line in lst:
    m = re.search(r'\.data:0051([0-9A-F]{4})\s+([A-Za-z_][\w@?]*)\s+dd\s+\?', line)
    if m: iat[int('0x51'+m.group(1), 16)] = m.group(2)
print('IAT 槽定义行', len(iat))
```

- 单站点核对：`rg -n '00412408|00412496' <lst>`（应看到 `mov ebx, timeGetTime` 与 `call ebx`）。
- IAT 写扫描：`rg -n 'mov\s+(dword ptr )?\[0x51D[0-9A-F]{3}' <lst>` 应为 0（目的操作数是槽的写）。

## 6. 待核

- 26 ns/次是**推算**，不是本轮实测；A/B 时以同二进制差值定性。
- 35 个 CFG 缺口只抬高上界，不影响已证 317 个站点。
- `0x41284A` 的 opcode 表缓存是另一件事（`opcode → handler`），不在本机制内。
