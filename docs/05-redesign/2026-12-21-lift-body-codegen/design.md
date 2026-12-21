# age-engine body C++ emitter — 设计（2026-12-21）

> 输入 = PE + 冻结 5,550 组 + `body_abi` 的 ABI resolution/manual override；输出 = 可 `-std=c++20 -fsyntax-only` 的
> C++ 函数体 + 空 stub + manifest/manual 清单。逐指令 lowering，不做高层 CFG/类型/对象/SSA 重建；不出现 guest
> 寄存器/EFLAGS/FENV/x87/SSE 状态。只读复用 `decode`/`ir`/`cfg`/`body_abi`/`thunk_classification`。
> 硬反证见 §9.1（`decisions.md §4` 列的若干 op 在当前 `Op` 表里不存在）。

## 1. 模块边界与文件清单（新增，均在 `apps/age-engine/`）

| 文件 | 内容 |
|---|---|
| `src/codegen/emit/emit.h`、`emit.cpp` | 公共 API/数据模型（§2）、`emit_function` |
| `src/codegen/emit/tables.h/.cpp` | `OpInfo`（操作数形态、flags 写/未定义/读 CF、结构类别）、`const OpInfo& op_info(Op)`、`std::string cond_expr(Cond, const FlagExpr&)` |
| `src/codegen/emit/render.h/.cpp`、`lower.h/.cpp` | `render_signature/support_header/manifest_*/manual_*`；`class FunctionLowerer`（§3） |
| `tests/body_emit_gen.cpp`、`tests/body_emit_guard.cpp` | 驱动（§2）；合成 byte 夹具守卫（§7） |

CMake（**只在文件末尾追加**）：`add_library(age_engine_emit STATIC src/codegen/emit/{emit,tables,render,lower}.cpp)` 链
`PUBLIC age_engine_analysis age_engine_core`；`age_engine_body_emit_gen` / `age_engine_body_emit_guard` 各链 `age_engine_emit`；
顶层 `add_test(NAME age-engine-body-emit COMMAND $<TARGET_FILE:age_engine_body_emit_guard>)`。

只读复用：`decode_instruction`/`DecodedInsn`/`Op`/`Cond`/`FlowClass`；`cfg.h` 的 `validate_normal_ranges` 与 `build_cfg`
（接受一切的 `CfgInsnClassifier`，只取块/边/顺序）；`abi/body_abi.h` 的 `ManualAbiOverride`、`BodyAbiResolution`、
`scan_body_function`、`complete_unused_registers`、`choose_tail_target`、`inherit_tail_abi`、`resolve_body_abi`；
`CodeRange`、`analysis/thunk_classification.h`、`loader/pe_image.h`。**不依赖**：`analyze_function`/`validate_instruction`
当门、`AbiFacts`、`FunctionTable`、`render_body_skeleton_definition`。既有 skeleton 路径/target 不改。

## 2. 公共 API / 数据模型

```cpp
namespace age::engine::codegen::emit {
enum class EmitStatus : u8 { EmittedAuto, EmittedLocalManual, ManualFunction };
enum class Reason : u8 { OpUnsupported, FormUnsupported, FpOrVector, StringOp, AtomicOp,
  SegmentOverride, FlagCrossBlock, FlagUndefined, FlagUnsupportedBit, FlagProducerUnsupported,
  IndirectCall, IndirectJump, UnknownTarget, CalleeAbiUnsupported, ArgAddressTaken, FrameIndexed,
  FrameSlotUnknown, EspRelative, UndefinedValue, CallArgMissing, CallArgUndefined, PushSurplus,
  PushCrossBlock, PopWithoutPush, ShiftVariable, DecodeFailed, CfgFailed, RangeNotFromEntry,
  UnsupportedControlFlow, LabelGroup, ImportThunkBody, AbiUnsupported, FrameModified,
  FrameRegisterRead, RetShapeConflict };
const char* reason_name(Reason) noexcept;  // 小写下划线，写 tsv
struct ManualSpot { guest_ea ea; u8 length; std::string mnemonic; Reason reason; std::string detail; };
struct ImportUse { guest_ea slot_ea; u8 arity; };
struct EmitAbiEntry { guest_ea ea; const abi::BodyAbiResolution* abi; bool label_only; };
struct EmitImportThunk { guest_ea entry_ea; guest_ea slot_ea; };
struct EmitIndex { std::span<const EmitAbiEntry> abis; std::span<const EmitImportThunk> imports; }; // 按 EA 升序
struct EmitInput { guest_ea entry_ea; std::span<const u8> code; /*从 entry 起*/ std::span<const abi::CodeRange> ranges;
  const abi::BodyAbiResolution* abi; const EmitIndex* index; std::string_view symbol, kind, parent, owner;
  bool import_thunk; bool extent_complete; };
struct EmitOptions { bool comments = true; bool shim_calls = true; };
struct EmitResult { EmitStatus status; std::string definition; std::vector<ManualSpot> spots;
  std::optional<Reason> whole_reason; std::string detail; std::size_t decoded_insns, lowered_insns;
  std::vector<ImportUse> imports; };
EmitResult emit_function(const EmitInput&, const EmitOptions&);
std::string render_support_header(std::span<const ImportUse>);
}
```

- 驱动参数：`age_engine_body_emit_gen <PE> <groups.tsv> <outdir> [manual-overrides|-] [group-ranges|-]`（同 skeleton 参数位）。
  解析 `groups.tsv` 6 列（header：ea/name/kind/static_insns/parent/owner）、`group-ranges.tsv` 的 `RANGE/INSN`、
  `load_manual_overrides_file`。`EmitIndex`：`abis` 每行 `{ea,&resolution,kind=="label"}`（指针须活到输出写完）；
  `imports` 只收 `classify_import_thunk` 命中的 proc 入口 `{entry_ea,iat_slot_ea}`。
- **两趟**。趟 1 每组建 inputs：`classify_import_thunk` → ranges（proc 用 `recover_function_extent`，其它 kind 用 sidecar，
  同 `tests/body_skeleton_gen.cpp` 的 `build_group_ranges`）→ `build_hull` → `scan_body_function` → 收集 direct calls
  到 `incoming` → `complete_unused_registers` → `choose_tail_target`/`inherit_tail_abi` → `resolve_body_abi`。
  **签名/参数/cleanup 的唯一来源 = `BodyAbiResolution`**（手动 override 优先）。趟 2：按 EA 升序 `emit_function`，
  拼 `functions.cpp`、收集 `imports`、写 `support.hpp`/`manifest.tsv`/`manual.tsv`（原子替换）。

## 3. Lowering 算法

### 3.1 入口、块、控制流
1. 整函数 manual（`ManualFunction`+`whole_reason`）：`input.import_thunk`→`ImportThunkBody`；kind==`label`→`LabelGroup`；
   `abi==nullptr` 或 `!abi->generated`→`AbiUnsupported`（detail=`unsupported_reason`）；`ranges.front().begin != entry_ea`→
   `RangeNotFromEntry`；`build_cfg` 失败→`DecodeFailed`（诊断是 decode_error）否则 `CfgFailed`；任一 insn
   `flow==FlowClass::Unsupported`→`UnsupportedControlFlow`。
2. 块 = `cfg.blocks`（EA 序），标签 `L_<8位大写EA>:`，块体用 `{...}` 包住（防 goto 跨初始化）。块尾：`ret`→`return <EAX>;`；
   函数内 `jmp`→`goto L_<target>;`；`jcc`→`if (<cond>) { <边赋值> goto L_target; }` + fallthrough 边赋值；
   块尾直接调用（无后继）→调用后 `return <EAX 或 {}>;`；fallthrough→边赋值 + `goto L_next;`（显式，不依赖布局）。
3. 边赋值：对每个后继 S、每个 `live_in(S)` 的 GPR g 发 `phi(S,g) = <块末 g 的当前值，不可用则 {}>;`。phi 名按块序预分配、
   函数顶声明 `std::uint32_t vN = {};`；块内新值就地声明。
4. 机械 liveness（GPR 粒度、排除 ESP/EBP）：块 use/def 后向不动点；部分写（8/16 位）同时算 use+def。定义性：入口块=ABI
   参数寄存器；其它块 `def_in=前驱 def_out 交`、`def_out=def_in ∪ 本块 32 位整写`。块内顺序推进 `available`；读不可用寄存器→
   manual `UndefinedValue`（发 `vN={}` 占位并标可用）。

### 3.2 GPR → C++ 值
- 生成期 `std::map<Gpr32,std::string> regs`；入口块绑定 ABI 参数名（`ecx_arg/edx_arg/eax_arg/ebx_arg/esi_arg/edi_arg`）
  与栈参数名 `arg<stack_off/4>`；其余入口不可用。**输出只出现 `v<十进制>` 与上述参数名**（phi 与普通值共用计数器，
  先按块序分配 phi，再按发射顺序分配）。
- 32 位整写：`std::uint32_t vN = <expr>;`；8/16 位写：合并 `(vOld & ~0xFFu) | ((<expr> & 0xFFu) << 8)`（高字节 `>>8 & 0xffu`；
  16 位 `0xFFFFu`）。读子寄存器：`(v & 0xFFu)`、`(v>>8)&0xFFu`、`(v & 0xFFFFu)`。全体 `std::uint32_t` 显式 `static_cast`，
  符号语义用 `std::int32_t`，不靠整型提升/signed 溢出 UB。
- 隐式寄存器：`cdq`→`edx=(int32_t(eax)<0)?0xFFFFFFFFu:0u`；`mul`→`u64 vP=u64(eax)*u64(src)`，EAX/EDX=低/高 32 位、CF=OF=(vP>>32)!=0；
  `div/idv`→`rt::div_result vD=rt::udiv32(edx,eax,d)`（或 `sdiv32`），EAX=q/EDX=r、全部算术 flags 未定义。
- `setcc`：目标字节 `= cond ? 1u : 0u` 合并进父寄存器，不改 flags。移位/循环仅 imm 计数、32 位；count=0 不改任何 flag；
  `sar` 用 `int32_t >>`；reg 计数→`ShiftVariable`；非 32 位→`FormUnsupported`。

### 3.3 flags（同块融合，不设变量）
- `struct FlagExpr { std::optional<std::string> cf,zf,sf,of; };` 块内保存**惰性 C++ 表达式**（只引用不可变值名 `vN`）；函数/块入口清空。
- 条件（c,z,s,o）：`O:o No:!o B:c Ae:!c E:z Ne:!z Be:c||z A:!(c||z) S:s Ns:!s L:s!=o Ge:s==o Le:z||(s!=o) G:!z&&(s==o)`；
  `P/Np`→`FlagUnsupportedBit`（PF/AF/DF 不跟踪）。
- 生产者（r=结果；add `c:r<a, o:((a^r)&(b^r))>>31`，sub/cmp `c:a<b, o:((a^b)&(a^r))>>31`）：`add/sub/cmp` 写 c,o,z,s；
  `and/or/xor/test` 写 c=0,o=0,z,s；`inc/dec` 写 z,s,o 且**保留旧 CF**；`neg` 写 c=(a!=0),o=(a==0x80000000),z,s；`sbb` 读旧 CF
  （不可用则 manual）、写 c,o,z,s；`shl/shr/sar` 计数≠0 写 c,z,s、o 仅 count==1；`rol` 计数≠0 写 c、o 仅 count==1，z/s 保留；
  `mul` 写 c=o、z/s 未定义；`div/idv` 全部未定义。`mov/lea/movzx/cdq/push/pop/setcc` 不写 flags。
- 消费：`jcc` 直接拼条件→`if (...)`；`setcc/sbb` 读所需位。位为空：块内**曾有**生产者→`FlagUndefined`（被 call/结构/不支持指令
  清空）；从未有生产者：入口块→`FlagUndefined`，非入口→`FlagCrossBlock`。不支持指令保守清空全部 flags（`FlagProducerUnsupported`）。
  不支持 jcc→`// MANUAL ...` + `if (false) { <边赋值> goto L_target; }` + fallthrough 照发。structural 的 `sub/add esp,imm`
  **清空全部 flags**（cmp→sub esp→jcc 必 manual）。

### 3.4 内存 / 栈 / 参数
- 地址 = `base+index*scale+u32(disp)`；**ESP/EBP 不物化**：`[ebp+8+4k]` 若 k 在 `abi->stack_params` 读=`arg<k>`、写=`arg<k>=v;`；
  `[ebp-d]` 局部槽：需要时函数内发一次 `const std::uint32_t vF = rt::frame_base();`，访问 `rt::rd32/16/8(vF + u32(-d))` /
  `rt::wr*(...)`；其它 `[ebp+...]`→`FrameSlotUnknown`；`[ebp+index]` 或 EBP 当 index→`FrameIndexed`；`[esp...]`→`EspRelative`；
  `fs:`→`SegmentOverride`（EH 后置）。一般内存 `rt::rd8/16/32`、`rt::wr8/16/32`（RMW 地址先存局部）；宽>32→`FormUnsupported`；
  LEA 取参数/局部地址或把 EBP/ESP 当值→`ArgAddressTaken`。
- 结构跳过（不产值）：`nop`；入口前缀 `push ebp`/`mov ebp,esp`/`sub esp,imm`/`push ebx/esi/edi`；每个 `ret` 前
  `pop edi/esi/ebx`/`leave`/`mov esp,ebp`/`pop ebp`；任意位置 `sub/add esp,imm`、`leave`、`mov esp,ebp`。其它写 ESP/EBP→
  整函数 `FrameModified`；把 ESP/EBP 读成值→整函数 `FrameRegisterRead`。
- `push/pop`（非结构）：每块 pending 队列 `std::vector<PendingArg{push_ea, value}>`；`push reg/imm/[mem]` 入队；`pop` 有 pending→
  赋给目标，空队列且目标为 callee-saved/EBP/ESP→结构跳过，否则 `PopWithoutPush`；块尾残留→`PushCrossBlock`。

### 3.5 调用
- 直接目标（只查 `index`，不做间接目标推断）：① 命中 `imports` 且 `options.shim_calls`→`rt::shim_<8位大写slot EA>`，
  参数=**全部 pending 逆序**（u32），返回 u32→EAX，记 `ImportUse{slot,arity}`；② 命中 `abis[]` 且 `generated` 且非 `label_only`→
  按 callee 签名序供参（`ecx_arg..edi_arg` 取当前值；`stack_params` 升序，`n=max(stack_off/4)+1`，offset 4k 取 `pending[n-1-k]`）；
  当前值不可用→`CallArgUndefined`、pending 不足→`CallArgMissing`（都用零占位+record）；pending 多于 n→`PushSurplus`（丢弃多出的）；
  目标栈参宽>32 或 ABI 形状不支持→`CalleeAbiUnsupported`（不 typed-call）。成功则 `std::uint32_t vN = guest_fn_<8位EA>(args...);`、
  EAX=vN、ECX/EDX 不可用、flags 清空、pending 清空；③ 间接调用→`IndirectCall`，目标未命中→`UnknownTarget`；
  两者发 manual call 占位：EAX=`vN={}`、ECX/EDX 不可用、flags/pending 清空。
- 直接尾 `jmp` 目标在函数外：命中 index 且有 ABI→`return guest_fn_<target>(args...);`；命中 import→`return rt::shim_<slot>(...);`；
  否则 `UnknownTarget`+`return <EAX 或 {}>;`。`ret`/`ret imm`→`return <EAX 或 {}>;`（EAX 不可用→`UndefinedValue`）。
  `cleanup/ret_imm` 只进 manifest/注释；不生成栈代码；自递归走②；调用点无 EA 派发/trampoline/FFI。

### 3.6 manual spot 与整函数占位
- 局部点：先 `// MANUAL @0x<ea> <mnemonic>: <reason>`；对 `insn.gpr_write_mask` 每个 GPR 发
  `std::uint32_t vN = {}; // placeholder for MANUAL @0x<ea>`（部分写也整值占位、标可用）；清 flags（保守）；不碰内存模型。
  不接受评论里出现 §7 的禁词。每条指令要么 lowered 要么 spot（不静默跳过）。
- `ManualFunction`：有 ABI→`render_signature`（同骨架命名），体=`{ // WHOLE_MANUAL: <reason> <detail>\n    return {};\n }`；
  无 ABI→`std::uint32_t guest_fn_<8位EA>()`。manifest status=`manual_function`。

## 4. support.hpp（生成物，全部空 stub）

```cpp
#pragma once
#include <cstdint>
namespace age::generated::rt {
struct div_result { std::uint32_t quotient; std::uint32_t remainder; };
std::uint8_t rd8(std::uint32_t); std::uint16_t rd16(std::uint32_t); std::uint32_t rd32(std::uint32_t);
void wr8(std::uint32_t,std::uint32_t); void wr16(std::uint32_t,std::uint32_t); void wr32(std::uint32_t,std::uint32_t);
std::uint32_t frame_base();   // 不透明 arena 帧基址；不暴露 ESP/EBP
div_result udiv32(std::uint32_t hi, std::uint32_t lo, std::uint32_t d);
div_result sdiv32(std::uint32_t hi, std::uint32_t lo, std::uint32_t d);
void trap(std::uint32_t reason);
std::uint32_t shim_<8位大写slot>(std::uint32_t a0 /*, ...*/);  // 每个 (slot,arity) 一个重载
}
```
定义（同头）：有返回值 `{ return {}; }`、void `{}`。无全局/线程局部/arena 状态；`functions.cpp` 只 `#include "support.hpp"`；
不提供 arena/context 参数（§9.2）。shim 按 arity 重载，同槽不同 arity 不冲突；不按 dll/name 命名。生成文件可单独 syntax-only。

## 5. 输出 / manifest 格式

- `functions.cpp`：头注 + `#include "support.hpp"` + `namespace age::generated {`；按 EA 升序，每函数前置注释块（EA/symbol/kind/
  status/ABI 摘要）再出定义 `std::uint32_t guest_fn_<8位大写EA>(<骨架参数>)`；无时间戳/绝对路径，LF。
- `manifest.tsv` 列：`ea, symbol, kind, parent, owner, status, primary_reason, manual_spots, reasons, decoded_insns,
  lowered_insns, extent_complete, abi_source(auto|manual|none), ecx, edx, stack_offsets, cleanup, ret_imm,
  return_unconfirmed, static_insns`；`reasons`=`reason=count`（按 reason 名排序）；status ∈
  `emitted_auto|emitted_local_manual|manual_function`；按 EA 升序。
- `manual.tsv` 列：`func_ea, symbol, spot_ea, spot_len, mnemonic, reason, action, detail`；action ∈
  `placeholder|manual_branch_not_taken|call_skipped|whole_function`；整函数行 `spot_ea=func_ea, mnemonic=-`；
  按 `(func_ea, spot_ea, reason, mnemonic)` 升序。
- v1→后续 >20 统计只用 `manual.tsv` 的 `(reason, distinct func_ea)` 与 `manifest.tsv` 的
  `status/manual_spots/reasons/decoded_insns/lowered_insns`；不写死计数。

## 6. v1 支持面与 manual 原因

- 结构/控制：`Nop, Push, Pop, Leave, Ret, Jmp(直接), Jcc, Call(直接)`。数据：`Mov, Lea, Movzx, Add, Sub, And, Or, Xor,
  Cmp, Test, Inc, Dec, Neg, Sbb, Setcc, Cdq, Mul, Div, Idv, Shl, Shr, Sar, Rol`（移位/循环仅 imm+32 位；Mul/Div/Idv 32 位经
  `rt` helper）；8/16 位按掩码合并。
- 一律 manual：`Fld`→`FpOrVector`、`Stosd`→`StringOp`、`Shld`→`OpUnsupported`、`Op::Unclassified`→（`fp_or_vector` 则
  `FpOrVector` 否则 `OpUnsupported`）、`lock`→`AtomicOp`、`rep`→`StringOp`。**当前 Op 表没有** `Not/Movsx/Imul/Adc/Cmov`。
- 原因枚举 = §2 `Reason`（小写下划线字符串）。整函数级：`decode_failed/cfg_failed/range_not_from_entry/
  unsupported_control_flow/label_group/import_thunk_body/abi_unsupported/frame_modified/frame_register_read/
  ret_shape_conflict`；其余为局部点级。`extent_incomplete` 只由 `extent_complete` 与 `abi.unknown_reasons` 报告，不阻断发射；
  `abi_unsupported` 覆盖 `resolve_body_abi` 的 `unsupported_reason` 与栈参宽>32；`ret_shape_conflict` 用于 `no_ret`/返回形状冲突。

## 7. 守卫 / 夹具（`tests/body_emit_guard.cpp`，合成 byte，无资产）

- 夹具沿用 `tests/body_abi_guard.cpp` 手写字节向量风格（文件内 `bytes_of` 等，不共享新头）；构造 `EmitInput`
  （4–8 条指令 + 单 `CodeRange` + 手工 `BodyAbiResolution` + 小 `EmitIndex`）。
- 用例：① 标准 EBP 帧 + `mov eax,1; leave; ret`→`EmittedAuto`；② 同块 `cmp; jne` 条件内联；③ `cmp; sub esp,8; jcc`→
  `FlagUndefined`（非入口块→`FlagCrossBlock`）；④ `mov al,1`（EAX 已定义）→含 `(vN & 0xFFFFFF00u)` 类合并；⑤ 直接 call 带
  ECX+栈参→`guest_fn_<target>(ecx_arg, arg0)`；⑥ call import 槽→`rt::shim_<slot>(`、`ImportUse`、support 重载；⑦ `call eax`→
  `ManualSpot{IndirectCall}`+`// MANUAL @0x`；⑧ `fld`/`lock add`→`FpOrVector`/`AtomicOp`；⑨ 两次 `emit_function` +
  `render_support_header` 逐字节相同。
- 对全部文本断言禁词：`r_e[a-z]{2}`、`f_(cf|zf|sf|of|pf|af|df)`、未带 `_arg`/`argN` 后缀的 `eax/ecx/...` 变量名、
  `ebp/esp/EFLAGS/FENV/fldcw/fnstcw/MXCSR/st0/xmm`（注释也须满足）。断言具体 lowering 形状，不断言全量计数，不跑全量 CTest。

## 8. 分阶段 / 最小验收

- **S1（v1）**：§1 全部文件 + §3 算法 + §4/§5 输出 + §7 守卫。构建
  `cd apps/age-engine && cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4`
  （必要时先 configure）；具名 `ctest --test-dir out -R age-engine-body-emit --output-on-failure`；全量报告（不入库）：
  `out/bin/age_engine_body_emit_gen <PE> .tmp/age-abi-all/groups.tsv .tmp/age-codegen/out-a .tmp/age-abi-all/manual-overrides.tsv
  .tmp/age-abi-all/group-ranges.tsv`，同命令写到 out-b，对 4 个产物 `sha256sum`/`certutil -hashfile` 两次一致；
  `c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/out-a .tmp/age-codegen/out-a/functions.cpp`。报告 status 分布与各 reason
  的 spot 数/影响函数数。
- **S2+**：按全量 `manual.tsv` 的 >20 类别排序，逐类替换 manual 分支而不改 v1 文件/API/status：typed 间接调用/vtable 槽
  （新 callable 表，无 EA 解析/FFI）；x87/SSE/FENV（`rt` 显式 mode/value helper 或 intrinsic）；string/atomic；EH/SEH。
  每次先做该类报告，再改 tables+lowering；v1 守卫必须继续绿。

## 9. 风险 / 需要父级裁决（以下均为 `<待核>`）

1. **硬反证（decisions §4 与当前 `Op` 表不符）**：`Op` 没有 `Not/Movsx/Imul/Adc/Cmov`；`decode.cpp:map_op` 把它们及除 Fld 外的 x87/SSE/MMX 落成 `Op::Unclassified`（`ir.h:178-267`）。故 §4 的 `not/movsx/imul/adc` 与 `Adc/Cmov` 消费无法 lowering；v1 记 `OpUnsupported`，请裁决 (a) 扩 `decode.cpp` 的 `Op` 表 或 (b) 接受 v1 manual、按 >20 报告再定。
2. **签名是否带 context/arena**：本设计严格沿用骨架签名（无 context），helper 在 `age::generated::rt` 隐式持有运行期；要显式传 arena/context 须改骨架签名与调用点，需裁决（默认不加）。
3. **import shim 参数推导**：v1 用调用点 pending push 数（全部）作 arity、全 u32、返回 u32、按 `(slot,arity)` 重载；不读 dll/name、不推 ECX/this；需确认。
4. **未知指令 flags 策略**：v1 保守清空全部 flags（后续消费→manual）；另一选项是"未知指令不改 flags"。需裁决（影响 manual 统计）。
5. **label-only 组**：v1 整函数 `LabelGroup`（它们是跳转标签，不是函数）；需确认目标集里的期望。
6. **跨块值**：v1 做 GPR liveness + 块边 phi（不透明 `vN`，函数顶声明、边赋值）；确认符合"仅局部 liveness/无寄存器状态"。
7. **返回形状**：v1 恒 `std::uint32_t`、忽略 EDX 返回、`return_unconfirmed` 只入 manifest；要 void/EDX 返回需 ABI 层补字段。
8. **range 在 entry 之前**：`group-ranges.tsv` 上测得 22 个组（19 collapsed + 3 proc）有低于 entry 的 range → 整函数 `RangeNotFromEntry`；需确认是丢弃前缀 chunk 还是另立入口。
9. **栈调整写 flags**：`sub/add esp,imm` 机械跳过且清空 flags，`cmp; sub esp; jcc` 必 manual（旧 validator 同坑）；确认此口径。
