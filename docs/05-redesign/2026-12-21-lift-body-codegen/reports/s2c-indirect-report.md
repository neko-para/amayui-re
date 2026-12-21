# age-engine body codegen — S2c 间接调用报告

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` §24。
主输出：`.tmp/age-codegen/generated/`（**22 件**）；确定性第二跑 `.tmp/age-codegen/.verify/`（22 件同哈希，比对后删除）。
**未 commit**；未改 decode / IR / validator / ABI 数据 / CMake；只改 `src/codegen/emit/**` 与
`tests/body_emit_{gen,guard}.cpp`（修复轮另新增 `tests/body_emit_driver_support.h`），
输出/脚本/报告在 `.tmp/age-codegen/`。

## 复审后修复轮（2026-12-21）

对象：`s2c-indirect-review.md` 的 P0/P1/P2（`decisions.md` §26）。本轮**不做 S2c-r2（目标解析）**；
未改 ABI 数据/解码器/CMake（共享辅助头与两份测试同目录，`#include` 直接解析，无需 CMake 改动）。

### 改动文件

- `apps/age-engine/src/codegen/emit/lower.cpp`
  - 新增 `pending_lost_` 与 `simulate_pending_lost()`：join 的 pending 丢失沿 CFG 传播到后继块；
    `clears_pending` 结构指令、会清 pending 的 call（direct call / 非 override 间接 call）、`ret`
    解除 taint；override 只消费自己的 `stack_args`，其余 pending 与 lost taint 保留（与
    `simulate_pending` / `compute_push_usage` 的 pending 模型一致）。
  - `infer_indirect_call` 改为接收逐点 `pending_lost`；lost 点记 `IndirectSignatureAmbiguous`，
    detail/note 为 `pending lost after join`。
  - `analyze_indirect_calls` 逐指令跟踪 lost：join 块内结构性清栈 / 清 pending 的 call 之后可恢复自动推断。
  - `run()` 对 `indirect_conflict_slots` 防御性排序并去重（`binary_search` 依赖升序）。
- `apps/age-engine/src/codegen/emit/emit.h`
  - 注明 `input.indirect_conflict_slots` 必须按升序。
- `apps/age-engine/tests/body_emit_driver_support.h`（新增，driver 与 guard 共享）
  - 严格 9 列 override TSV 解析（表头接受、末尾空 note 接受、8 列拒绝、重复/非法拒绝）；
  - 冲突槽分组辅助（保守口径：manual 候选与 override 定义都参与；返回值按槽升序）。
- `apps/age-engine/tests/body_emit_gen.cpp`
  - 改用共享解析/分组；用法补上严格 9 列说明；`body_emit_driver_support.h` 为唯一新增测试头。
- `apps/age-engine/tests/body_emit_guard.cpp`
  - 新增 join 后继块 lost（复审合成字节，调用点 0x00401016）、join 后结构性清栈恢复 auto
    （调用点 0x00401018）、跨块 override 保留 pending（override 0x0040100C 消费 p1，后继块
    0x00401012 仍见 p0）、冲突槽乱序防御排序；新增 driver 共享辅助守卫。
- `.tmp/age-codegen/OUTPUT.md`、`decisions.md` §24.2、本报告：统一严格 9 列口径；修正入口点表述。

### 生成账目（修复前 → 修复后）

`bash .tmp/age-codegen/regenerate.sh` → exit 0；第二跑写 `.tmp/age-codegen/.verify/`，22 件
sha256 与 `generated/` 全部一致（`s2c-fix-final-hashes.txt`），比对后已删除 `.verify/`。
16 个 part 逐个 `c++ -std=c++20 -fsyntax-only` 通过。

| 指标 | 修复前 | 修复后 | 变化 |
|---|---:|---:|---:|
| `indirect_calls.tsv` auto_inferred | 2,433 | 2,377 | −56 |
| `indirect_calls.tsv` auto_override | 0 | 0 | 0 |
| `indirect_calls.tsv` manual_ambiguous | 1,885 | 1,941 | +56 |
| `indirect_calls.tsv` manual_unsupported | 7 | 7 | 0 |
| `manual.tsv` 行数（含表头） | 50,048 | 50,166 | +118 |
| `manual.tsv` 数据行 | 50,047 | 50,165 | +118 |
| `manual.tsv` indirect_signature_ambiguous | 1,549 | 1,605 | +56 |
| `manual.tsv` call_args_unconsumed | 14,933 | 14,995 | +62 |
| `incompatible.tsv` 行数（含表头） | 9,621 | 9,677 | +56 |
| `incompatible.tsv` 数据行 | 9,620 | 9,676 | +56 |
| local spots（manifest/stdout） | 49,712 | 49,830 | +118 |
| `indirect_slot_conflicts` | 77 | 77 | 0 |

- 逐点状态变化：**81** 个 auto_inferred → manual_ambiguous（lost taint 覆盖到后继块），
  **25** 个 manual_ambiguous → auto_inferred（旧实现按“整块 join conflict”保守标记，块内先清栈 /
  清 pending 后现在可恢复），净 −56。另有 128 个 manual 点的 note 发生变化：**73** 个从
  `pending incomplete at join` 改为 `pending lost after join`、**24** 个去掉旧的块级 join 原因、
  **31** 个原本没有 join 原因而新增 lost 原因（合计 128；按修复前/后 `indirect_calls.tsv` 逐点比较）。
- 复审临时测量给出约 −317（其描述只提“遇结构性 `clears_pending` 解除”）；§26 合同把
  “会清 pending 的 call / ret”也列为解除点，且按逐指令跟踪，故实测为净 −56。旧块级标记在
  清栈后错误保留的 25 点同时被纠正。诊断性对照（临时改源，已还原并核对 sha256）：只保留
  “结构性 `clears_pending` 解除”时重生成得 `auto_inferred=2,123`（−310，与复审约 −317 同量级）；
  加入 `call / ret` 解除后为 `2,377`（−56）。
- 受影响点抽样（`indirect_calls.tsv`）：
  - 新 manual：`0x00404F50`（`call(m_abs32)`，note `target_abs=0x0051D02C; pending lost after join`）、
    `0x0040854A`（`call(r32)`，note `pending lost after join`）、`0x004395FD`、`0x0043C967`、
    `0x00440E61`、`0x00454CDC`（`call(m_abs32)`，note 含 `pending lost after join`）。
  - 恢复 auto：`0x00407677`（旧 note `pending incomplete at join` → `auto_inferred -`）、
    `0x004591CC`、`0x004591F0`、`0x0048520D`、`0x0049810F`。
- override 仍为 **0 个**（无 override 文件）；修复后 `auto_override=0`。

### 守卫与变异证据

- 具名构建 `age_engine_body_emit_gen` / `age_engine_body_emit_guard`，运行
  `ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure` → **1/1 Passed**。
- 变异自检（均临时改源、重建 guard、运行具名 CTest，实测 exit 1 / ctest failed，然后从
  `mutation-backup-s2c-fix/` 恢复并用 `sha256sum -c s2c-fix-final-src-hashes.txt` 核对）：
  1. 关闭 lost 后继传播（`if (false && out_lost[p])`）→ FAIL
     `s2c fix join successor lost: ...`（5 条）；证明 P0 守卫锁住“join 后继块仍 auto”的回归。
  2. 关闭 `simulate_pending` 的 override 分支（`if (false && ov != nullptr)`）→ FAIL
     `s2c fix cross-block override keeps pending: ...`（4 条）；证明 P2.1 跨块保留守卫生效。
  3. 把严格 9 列放宽为接受 8 列 → FAIL `s2c driver override: 8 columns rejected` 等 2 条；
     证明 P1 口径守卫生效。
- 新增守卫覆盖：join 后继块 manual（detail/note 含 `pending lost after join`）、join 后先结构性
  清栈再 push 再间接调用恢复 auto、跨块 override 只消费 `stack_args`、乱序 conflict slots 防御排序、
  8 列拒绝 / 9 列含末尾空 note 接受 / 重复与非法拒绝、冲突分组包含 manual 候选与 override
  （保守口径，§26 裁决 1）。

> 以下 §0–§9 为 S2c 初版（**修复前**）报告：其中的计数与结论保留作对照，不代表修复后产物。

## 0. 结论

- `call r32`、`call(m_abs32)`、可由现有 read 计划给出值的 `call [mem]`（含 `m_mem32`、可用的 `m_ebp32`）
  已按 §24.1 的 R-A+ 规则推断签名并生成 typed 间接调用：
  `eax = rt::call_indirect<std::uint32_t(... /*ecx*/, ... /*arg0*/)>(target, ecx, ..., pN);`
- `support.hpp` 新增空 variadic template stub `call_indirect<Fn>(target, args...)`；**无运行时签名检查**、
  无 trampoline/FFI、无目标 EA 静态解析。间接 `jmp` 保持 manual（不变，443 条）。
- 全量 5,550 组：间接调用点 **4,325 / 1,379 函数**。auto_inferred **2,433 / 906 函数**；
  manual_ambiguous **1,885 / 825 函数**；manual_unsupported **7 / 5 函数**；auto_override 0（本轮无 override 文件）。
  间接调用 manual spot 行数 **4,325 → 1,892**（−2,433）。
- `incompatible.tsv` 新增 1,892 条 `kind=indirect_call`（reason 为下面四个 `indirect_*` 之一，全部 fail-closed）。
- 具名 CTest `age-engine-body-emit` 1/1 Passed；22 件两次生成同哈希；16 part 逐个 `-fsyntax-only` 16/16；
  C++/头文件禁词扫描 0 命中；5 个守卫变异实测红并已还原（含目标寄存器误当实参、忽略同槽冲突、
  override 不生效、栈参顺序反、无效 override 不报错）。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/emit.h`
  - 追加 `Reason`：`IndirectSignatureAmbiguous`、`IndirectSignatureUnsupported`、`IndirectTargetAmbiguous`、
    `IndirectTargetUnsupported`（既有枚举值不变）。
  - 新增 `IndirectOverride`（`call_ea, ecx..edi, stack_args, note`）、`IndirectStatus`、
    `IndirectCallRecord`（`indirect_calls.tsv` 每行数据）。
  - `IncompatibleCall` 追加 `indirect`（用于 `kind=indirect_call`）；`EmitInput` 追加
    `indirect_overrides` / `indirect_conflict_slots`；`EmitResult` 追加 `indirect` / `override_errors`。
- `apps/age-engine/src/codegen/emit/emit.cpp`：新 reason 名与 `indirect_status_name`。
- `apps/age-engine/src/codegen/emit/lower.cpp`
  - `PendingEntry` 记录 push 操作数宽度；新增 `IndirectPlan` 与 `analyze_indirect_calls()`。
  - 推断（§24.1）：栈参 = 调用点 pending（arg0=栈顶）；ECX/EDX 仅同基本块**可见显式写**；
    `call r32` 目标寄存器排除出实参；目标寄存器同块无写→target ambiguous；
    调用点分支目标/非入口块首、或多前驱 pending 丢失→signature ambiguous；
    `call(m_abs32)` 同绝对槽多签名→非 override 点 ambiguous；save-like pending（EBX/ESI/EDI 在 push 前
    无显式写）→ ambiguous；push 宽度≠32、N>16、目标 read 计划失败→unsupported；
    入口继承 ECX/EDX（函数 ABI 有该寄存器且此前从未显式写）→ ambiguous。
  - 只消费签名中 `stack_args` 个 top pending；override 多出的 pending 保留（pending 流/快照使用/发射三处一致）。
  - `simulate_pending` / `compute_push_usage` / `emit_body` 接入间接调用；`check_instruction` 不再把间接 call
    一律判 manual。
- `apps/age-engine/src/codegen/emit/render.cpp`：`support.hpp` 增 `call_indirect` 空 stub。
- `apps/age-engine/tests/body_emit_gen.cpp`
  - 第 6 位置参数 `[indirect-overrides.tsv|-]`（TSV：`call_ea ecx edx eax ebx esi edi stack_args note`，
    `#` 注释、可选 header；0/1 严格、stack_args≤255、重复 call_ea 报错）。
  - 两阶段发射：先按 override 发射收集所有间接点；按**绝对目标槽**（`call(m_abs32)`）建立签名集
    （含 override 定义）；>1 种签名时把槽列表回传 emitter 重发（非 override 点变 manual，override 信任）。
  - override fail-closed：`call_ea` 不存在 / `stack_args > pending` / 选中的栈 push 宽度≠32 /
    override 点目标无法形成 → 打印错误并 `exit 2`。
  - 输出 `indirect_calls.tsv`（15 列，按 `(func_ea, call_ea)` 排序）；`incompatible.tsv` 的间接行
    `kind=indirect_call`；stdout 追加 indirect 计数。
- `apps/age-engine/tests/body_emit_guard.cpp`：更新 2 处旧断言；support header 断言；
  新增 `guard_s2c_indirect_calls()`（详见 §6）。
- `.tmp/age-codegen/regenerate.sh`：传第 6 参数（可选脚本参数，默认 `-`）；`OUTPUT.md` 补 `indirect_calls.tsv`
  与 override 用法。

## 2. 推断/输出口径（实现细节）

- 签名顺序严格按 generated 函数 ABI：`ecx, edx, eax, ebx, esi, edi, arg0, arg1, …`；
  自动推断只含 ECX/EDX/栈参；override 可定义任意 `eax/ebx/esi/edi` 形参。
- 目标表达式：`r32`→当前寄存器变量；`m_abs32`→`rt::rd32(0x........)`；
  一般内存/段内存/frame/stack-arg→`read_operand` 现有 read 计划的表达式
  （`rt::rd32(addr)` / `fs|gs_read32(addr)` / `rt::rd32(rt::frame_base()+off)` / `argN`）。
- `target_kind` 列：`reg` / `abs` / `mem` / `ebp`（无法形成目标时为 `unknown` 或按操作数归类）。
- 调用后 `eax` = 返回值；ECX/EDX/flags 不改写（与 direct call 同口径）。
- `indirect_calls.tsv` 列：`func_ea, symbol, call_ea, form, target_kind, ecx, edx, eax, ebx, esi, edi,
  stack_args, status, reason, note`；auto 点 `reason=-`；manual 点 `reason=indirect_*`；
  abs 目标的 `note` 带 `target_abs=0x...`，override 点带 override note，manual 点带全部歧义/不支持原因。
- 入口块首不按 join 处理（与 census `join_like = is_block_start && !at_func_entry` 一致）：函数入口无前驱，
  pending 确定。全量中 `call_ea == func_ea` 的间接点只有 2 个：`0x004F094A` 是签名冲突
  `0x0051D0D0`（`indirect_signature_ambiguous`），`0x00506A04` 是 target register `eax` inherited
  （`indirect_target_ambiguous`）。两者本就 manual，计数不变；但若严格按“任何块首”，其
  detail/note 会多出 `block head/join` 一类文本，**不能声称生成文本逐字不变**。

## 3. 计数前后（before = S2c-FS 产物；after = 本次 `generated/`）

| 指标 | 前 | 后 | 变化 |
|---|---:|---:|---:|
| status emitted_auto | 1,252 | 1,435 | +183 |
| status emitted_local_manual | 3,963 | 3,780 | −183 |
| status manual_function | 335 | 335 | 0 |
| local spots（manual_spots_local） | 56,232 | 49,712 | −6,520 |
| manual rows（含 whole） | 56,567 | 50,047 | −6,520 |
| incompatible_calls | 7,728 | 9,620 | +1,892 |
| `manual.tsv` reason=indirect_call | 4,325 | 0 | −4,325 |
| `manual.tsv` reason=indirect_signature_ambiguous | 0 | 1,549 | +1,549 |
| `manual.tsv` reason=indirect_target_ambiguous | 0 | 336 | +336 |
| `manual.tsv` reason=indirect_target_unsupported | 0 | 7 | +7 |
| `manual.tsv` reason=call_args_unconsumed | 19,020 | 14,933 | −4,087 |

对账：local spots Δ = −4,325（旧 indirect_call）−4,087（旧间接 manual call 的 pending 记账）
+1,892（新 indirect_* manual）= **−6,520**。间接调用 manual 点从 4,325 降到 1,892；其余 2,433 个变成 live
（其 pending 不再记 `call_args_unconsumed`，故额外少 4,087 条）。

### 间接调用点分布（`indirect_calls.tsv`，4,325 行 / 1,379 函数）

| status | sites | 函数 |
|---|---:|---:|
| auto_inferred | 2,433 | 906 |
| auto_override | 0 | 0 |
| manual_ambiguous | 1,885 | 825 |
| manual_unsupported | 7 | 5 |
| 合计 manual | 1,892 | 829 |

| form | auto_inferred | manual_ambiguous | manual_unsupported |
|---|---:|---:|---:|
| call(r32) | 2,126 | 569 | 0 |
| call(m_abs32) | 96 | 1,280 | 0 |
| call(m_mem32) | 199 | 34 | 0 |
| call(m_ebp32) | 12 | 2 | 7 |

| manual reason | sites |
|---|---:|
| indirect_signature_ambiguous | 1,549 |
| indirect_target_ambiguous | 336 |
| indirect_target_unsupported | 7 |
| indirect_signature_unsupported | 0（语料无 push 宽度≠32 / N>16；合成守卫覆盖） |

- `call(m_mem32)`/`call(m_ebp32)` 按 §24.1 使用现有 read 计划：`m_mem32` 199 个 auto、
  `m_ebp32` 12 个 auto；`m_ebp32` 另 7 个因 `frame_slot_unknown`（无可识别 frame/未声明栈槽）判 unsupported。

## 4. 同槽签名冲突（`call(m_abs32)` 按绝对地址分组）

- 冲突槽 **77 个**；带冲突原因的 manual 点 **1,251 个 / 577 函数**；其中 **892 个点除冲突外没有其它歧义原因**
  （即冲突本身把它们从可推断推到 manual；数量级接近 census R-A+ 的 874 个 conflict sites）。
- 签名集包含该槽所有 `call(m_abs32)` 点的候选签名（包括本来就因其它原因 manual 的点）与 override 定义；
  这是保守口径（见 §8 待裁决）。
- Top 冲突槽（槽符号名仅用于报告，用只读 `.lst` 查得；实现不读 `.lst`）：

| 槽 | 符号 | sites | 不同签名数 | 众数签名 (ecx,edx,eax,ebx,esi,edi,stack) |
|---|---|---:|---:|---|
| 0x0051D148 | LeaveCriticalSection | 161 | 5 | (0,0,0,0,0,0,1) ×117 |
| 0x0051D144 | EnterCriticalSection | 110 | 6 | (0,0,0,0,0,0,1) ×88 |
| 0x0051D160 | GetLastError | 96 | 3 | (0,0,0,0,0,0,0) ×92 |
| 0x0051D378 | wsprintfA | 60 | 9 | (0,0,0,0,0,0,3) ×25 |
| 0x0051D14C | SetEvent | 56 | 6 | (0,0,0,0,0,0,1) ×35 |
| 0x0051D028 | SelectObject | 46 | 5 | (1,1,0,0,0,0,2) ×21 |
| 0x0051D158 | CloseHandle | 43 | 4 | (0,0,0,0,0,0,1) ×23 |
| 0x0051D130 | ReadFile | 39 | 4 | (1,1,0,0,0,0,5) ×24 |
| 0x0051D450 | timeGetTime | 35 | 5 | (0,0,0,0,0,0,0) ×25 |
| 0x0051D17C | InterlockedDecrement | 34 | 6 | (0,0,0,0,0,0,1) ×22 |

- 冲突原因 detail/note 例：`signature conflict at target slot 0x0051D11C`。

## 5. 手动 override（第 6 位置参数）

- 驱动：`age_engine_body_emit_gen <PE> <groups.tsv> <outdir> [manual-overrides|-] [group-ranges|-]
  [indirect-overrides|-]`；`.tmp/age-codegen/regenerate.sh [indirect-overrides.tsv|-]`（默认 `-`）。
- TSV：**严格 9 列** `call_ea<TAB>ecx<TAB>edx<TAB>eax<TAB>ebx<TAB>esi<TAB>edi<TAB>stack_args<TAB>note`
  （末尾 `note` 可为空但列不能少）；0/1、stack_args 为 4 字节栈参个数、`#` 开头为注释、
  可选 header（`call_ea ... ecx` 行被跳过）；8 列数据行拒绝。
- 语义：override 点直接按定义签名生成 live typed call；`stack_args` 必须 ≤ 该点 pending 数；
  只消费 top `stack_args` 个 pending，多出的保留；override 点信任（不受 join/继承/冲突规则影响），
  但目标本身无法形成时按无效 override 报错。
- fail-closed 实测（第 6 参数）：

  ```
  # call_ea 不存在
  [body-emit-gen] indirect override call_ea 0x12345678 is not an emitted indirect call site   exit=2
  # stack_args > pending
  [body-emit-gen] indirect override @0x004010D5: stack_args 2 exceeds pending 1              exit=2
  # 目标 read 计划失败
  [body-emit-gen] indirect override @0x004E789A: target unsupported: target memory read plan failed: frame_slot_unknown (...)  exit=2
  # 重复 call_ea
  [body-emit-gen] indirect override line 2: duplicate call_ea 0x004010D5                     exit=2
  ```

- 本轮 `generated/` **没有应用任何 override**（`auto_override=0`）；用临时 override 验证过端到端：
  对 `0x004010D5`（原本 target 继承 manual）定义 `stack_args=1` 后，输出 `auto_override=1`、
  `manual_ambiguous 1885→1884`、`incompatible 9620→9619`，生成 `eax = rt::call_indirect<std::uint32_t(std::uint32_t /*arg0*/)>(edi, p0);`。
- 目前没有被 override 的语料点清单；人工定义时按 `indirect_calls.tsv` 的 status/reason 选点即可。

## 6. 生成样例

- `call(r32)` + 栈参 + ecx/edx（合成守卫）：

  ```cpp
  eax = rt::call_indirect<std::uint32_t(std::uint32_t /*ecx*/, std::uint32_t /*edx*/, std::uint32_t /*arg0*/)>(eax, ecx, edx, p0);
  ```

- 全量样例（`generated/functions_06.cpp`）：

  ```cpp
  eax = rt::call_indirect<std::uint32_t(std::uint32_t /*ecx*/, std::uint32_t /*arg0*/)>(edx, ecx, p1);
  ```

- `call(m_abs32)`：

  ```cpp
  eax = rt::call_indirect<std::uint32_t()>(rt::rd32(0x12345678u));
  ```

- `call(m_mem32)` / `call(m_ebp32)`：

  ```cpp
  eax = rt::call_indirect<std::uint32_t()>(rt::rd32(eax + 0x00000004u));
  eax = rt::call_indirect<std::uint32_t()>(arg0);
  ```

- override（合成守卫，含 EAX/EBX/ESI/EDI 形参与两个栈参）：

  ```cpp
  eax = rt::call_indirect<std::uint32_t(std::uint32_t /*ecx*/, std::uint32_t /*eax*/, std::uint32_t /*ebx*/, std::uint32_t /*esi*/, std::uint32_t /*edi*/, std::uint32_t /*arg0*/, std::uint32_t /*arg1*/)>(edx, ecx, eax, ebx, esi, edi, p1, p0);
  ```

- `support.hpp`：

  ```cpp
  template <class Fn, class... Args>
  std::uint32_t call_indirect(std::uint32_t target, Args... args) {
      (void)target;
      ((void)args, ...);
      return {};
  }
  ```

## 7. 守卫与变异

`guard_s2c_indirect_calls()` 覆盖：r32 + 栈参 + ecx/edx；目标寄存器排除（call edx 不把 edx 当实参）；
cdq/mul 隐式写不算；继承 target → manual；块首/分支目标 → manual；多前驱 pending 丢失（join 后非块首 call）
→ manual；m_abs32 同槽冲突 → manual 且 override 信任；override 含 eax/ebx/esi/edi + 栈参顺序；
override `stack_args < pending` 时多余 pending 保留给下一次调用；save-like（EBX/ESI/EDI 未写前 push）→ manual、
先写则 auto；16 位 push 宽度 → manual_unsupported；>16 栈参 → manual_unsupported；
override 非法（stack_args 超 pending、目标不可形成）→ `override_errors`；m_mem32 / m_ebp32（可 plan / 不可 plan）
目标形态；入口继承 ECX/EDX → manual，同块写则 auto。
`guard_support_header` 断言 `call_indirect` 空 variadic template 形状。另用独立 `-fsyntax-only` 编译检查
0/1/2/8 参数的 `call_indirect` 调用与全部 16 part。

变异（均临时改 `lower.cpp`、重建 guard、实测 exit=1，然后从
`mutation-backup-s2c-indirect/lower.cpp` 恢复并比对 sha256 `443322a5…`）：

| # | 变异 | 实测红（首条 FAIL） |
|---|---|---|
| 1 | 去掉目标寄存器排除（edx 误当实参） | `FAIL s2c indirect target register excluded: shape: ...(edx, ecx);` |
| 2 | 忽略同槽冲突（`if (false && …binary_search…)`） | `FAIL s2c indirect slot conflict: no live call` |
| 3 | override 不生效（`ov = nullptr`） | `FAIL s2c indirect slot conflict override: auto status ...` 等 18 条 |
| 4 | 栈参顺序反（`pending_[k]` 替代 `pending_[n-1-k]`） | `FAIL s2c indirect override live: shape: ...(edx, ..., p1, p0);` |
| 5 | 无效 override 不报错（跳过 `err` 分支） | `FAIL s2c indirect override error: stack_args exceeds pending` |

既有守卫（direct call / gate / join pending / x87 / FS 等）全部保持绿。

## 8. 验收命令与读数

```bash
cd apps/age-engine && cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure   # 1/1 Passed
bash .tmp/age-codegen/regenerate.sh                                                     # exit 0 → generated/ 22 件
apps/age-engine/out/bin/age_engine_body_emit_gen ... .tmp/age-codegen/.verify ... -     # exit 0 → .verify/ 22 件
# 两目录 22 件 sha256 全部一致（s2c-indirect-final-hashes.txt）；.verify 比对后删除
for f in .tmp/age-codegen/generated/functions_*.cpp; do c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/generated "$f"; done  # 16/16
# support.hpp + call_indirect 0/1/2/8 参调用 -fsyntax-only：通过
# C++/头文件禁词扫描（cf/zf/sf/of/pf/af/eflags/fenv/fldcw/fnstcw/mxcsr/st0..st7/trampoline/asm/ffi/phi/vN/r_ex…）：0 命中
```

主输出 stdout 摘要：`status_emitted_auto=1435`、`status_emitted_local_manual=3780`、`status_manual_function=335`、
`manual_spots_local=49712`、`manual_rows=50047`、`incompatible_calls=9620`、`indirect_calls=4325`、
`indirect_auto_inferred=2433`、`indirect_manual_ambiguous=1885`、`indirect_manual_unsupported=7`、
`indirect_slot_conflicts=77`、`output_parts=16`。

## 9. 没做 / 边界 / 待裁决

- **间接 jmp** 本轮不做（`IndirectJump` manual 443 条不变）；无目标 EA 静态解析、无运行时句柄表/签名检查
  （`call_indirect` 是空 stub，运行期语义后置）。
- **没有 commit**；未改 ABI 骨架/overrides/组数据/CMake/decoder/validator。
- **待裁决 1（冲突签名集）**：当前把某绝对槽上所有 `call(m_abs32)` 点（含因其它原因本来 manual 的点）的候选签名
  + override 定义一起算冲突；892 个点因此单靠冲突变 manual。若只统计“本来可推断”的点，冲突面会更小；
  当前取保守口径（与 census R-A+ 思路一致）。
- **待裁决 2（入口块首）**：函数入口块首不按 join 判 manual（无前驱，pending 确定；与 census join_like 一致）。
  语料只有 2 个 `call_ea == func_ea` 的间接点：`0x004F094A` 是签名冲突 `0x0051D0D0`、
  `0x00506A04` 是 target `eax` inherited；二者都已因各自原因 manual，计数不变，但若严格按“任何块首”
  detail/note 文本会变，**不能声称生成文本不变**。
- **override 语义边界**：override 可覆盖 join/继承/save-like/同槽冲突等**签名歧义**；若目标本身不可形成
  （read 计划失败）或 `stack_args > pending`，按无效 override `exit 2`（不静默降级）。
- 语料中 `indirect_signature_unsupported`（push 宽度≠32 / N>16）为 0 行；仅合成守卫覆盖。
- `call(m_ebp32)` 依赖现有 frame/栈槽计划，7 个 `frame_slot_unknown` 点保持 manual_unsupported；
  `call(m_mem32)` 在 read 计划可用时自动推断（199 个 auto），与 census 旧口径（`.lst` 看不到内存目标时全部 manual）
  有意不同。
