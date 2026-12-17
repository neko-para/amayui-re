# cost-eh — C++ EH + SEH4 实现成本评估（2026-12-17）

- 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，HEAD `75ba08b7`，无 `dev` worktree）。只读评估，只写 `.tmp/redesign-verify/cost-eh.md`。
- 本 slice 只估 **A：guest C++ EH + SEH4 的翻译/运行时成本**。不含硬件 fault 捕获、`_set_se_translator` 桥（交由 `cost-fault`）、基础翻译器、RTTI 实现本身、ABI 签名推断、栈机制实验、AGERC、产品级验收。
- 标签口径：`[已核]` = 我在本轮读到了原始报告/代码中的可复跑读数（主要引用各 slice 的已核报告；本次复跑单独标明）；`[推断]` = 由已核事实推出但未直接观测；`[估]` = 人日/风险估计，不是读数。
- 本报告不裁决“支持/不支持”；方案选择与偏差登记留给用户/父级。人日口径 = **单工程师，含实现 + 自测，不含产品级验收、跨组集成等待、环境/设备等待**；这是**增量**成本，不是从头做整个 lift。

---

## 0. 结论摘要（给预算/排期用）

| 项目 | 范围 [估] | 口径 / 依赖 | 置信度 |
|---|---|---|---|
| **完整集 A1**：C++ EH 元数据→host C++ try/catch/cleanup（宿主 EH 替换 guest EH 运行时）+ 39 个 SEH4 帧翻译 + `exception_ptr`/PTD 同步，不做整套 CRT 替换 | **约 50–90 人日**（点估 65–75） | 假设基础翻译器/ABI/栈/函数表/RTTI 数据/guest 内存 helper 已在；不含 cost-fault、产品验收 | **中低**（低估风险主要是 CFG 结构化与 SEH4/对象模型细节） |
| **最小可用集 M**：cleanup-only + typed catch + catch-all + rethrow + 同帧 cleanup+catch（语料形态），不含 SEH4、`exception_ptr`、通用 CTA/base/PMD、嵌套 try | **约 30–55 人日**（点估 ~40） | 同上；对 SEH4/`exception_ptr`/嵌套等给显式偏差/abort | **中** |
| 从最小集补到完整集的增量 | **约 20–35 人日** | 包增量见 §4.2 | 中低 |
| **方案 B**：自实现 guest EH 运行时替代/部分替代 host EH | **约 80–150+ 人日**（数量级参考，低置信度） | 含自研 unwinder/帧链/handler 搜索等；与“无 guest ESP/EBP + host 栈在 arena”结构冲突 | **低** |
| **方案 C2**：用替换 39 个 SEH4 帧所属 CRT 函数来消除 SEH4 | **在 A 之上额外约 30–70 人日**（仅“全部替换”时；高风险） | 表中各函数的全成本多数属于启动/线程/CRT/RTTI/FP slice，不能直接相加；且仍需 C++ EH 翻译 | 低 |
| SEH4 只做 cleanup（33 条 filter=0 记录）、filter/AV/FP 先不做 | 约 **5–9 人日**（SEH4 包的下段） | AV/FP 判定与 fault record 依赖 cost-fault | 中 |

**最影响预算的三件事**（详见 §6）：

1. **CFG + `nIPMapEntries=0` 状态范围恢复/结构化**（`[已核]` 544/544 无 IP map；2853 条状态写，其中 2279 立即数/574 寄存器或其他；6 个 try 函数需要常量传播；75 个 try 函数）；若 guest 区域不可结构化，低层 C++ 的 `try` 不能直接容纳，成本会明显上移。
2. **SEH4（39 帧/47 record/14 filter）+ `exception_ptr`/PTD**：都真实存在且多数在 CRT/STL/ConcRT，不能靠“无 _except_handler4 名称”或“无业务 try”忽略。
3. **异常对象 copy/dtor/匹配 与 handler 出口**：CTA 有 27/35 个 ThrowInfo 带多 CT，`copyFunction` 55/65、`pmfnUnwind` 26/35；146 个 handler 中只有 42 个的 `mov eax,imm; ret` 续延形态已核，其余 104 个出口形态未分类。

---

## 1. 范围定义

### 1.1 什么叫“完整 C++ EH + SEH4 语义”

以**目标语料中实际存在的 guest 可见语义形态**为范围，而不是只覆盖“正常成功路径” [推断/口径]：

- **guest C++ EH**：由 MSVC x86 `FuncInfo`/`UnwindMap`/`TryBlockMap`/`HandlerType`/`ThrowInfo`/`CatchableTypeArray`/`CatchableType` 及 `__CxxThrowException` 调用点驱动的异常语义；包括：
  - 817 个 EH 函数（707 标准序言 + 110 `__EH_prolog3*`：95/11/3/1）、544 个 FuncInfo、75 个 try/catch 函数、108 个 TryBlockMap、146 个 HandlerType（94 catch-all + 52 typed；typed 11 种类型）、742 个 cleanup-only 函数 [已核：eh-patterns §0/§1.2]；
  - `__CxxThrowException` 全量 **374** 个直接 call（288 visible + 86 hidden = 85 collapsed FUNCTION + 1 collapsed CHUNK）；330 typed / 44 零参数 rethrow call 点；另有 4 个 handler 用 `jmp` 到共享 call 点做 rethrow（按控制流 rethrow ≥48）；42 是 `.lst` visible 零参数口径 [已核：eh-patterns §0/§1.3]；
  - catch 语义：typed 44 按值 / 3 按引用 / 5 const 引用；catch-all 81（`EHFlags=0`，`adj=0`）+ 13（`EHFlags=1`，`adj=0x40=HT_IsStdDotDot`）；21 个 try 块/9 个函数同一 handler 数组含 typed + catch-all，catch-all 在最后 [已核：eh-patterns §1.2.2]；
  - 异常对象生命周期：`ThrowInfo.pmfnUnwind` 26/35 非空；`CT.copyFunction` 55/65 非空；`__BuildCatchObject`/`__BuildCatchObjectHelper`/`___DestructExceptionObject` 存在；`std::bad_alloc` 按值 catch 析构的真实样本（`0x50C9DD`/`0x50CB3E`）；`__TI2PAD` 字符串字面量 throw 19 个点 [已核：eh-patterns §1.2.5–1.2.6]；
  - 异常转移与清理：同帧 cleanup+catch 14 函数/16 try 块（22 个 try 函数有非空 unwind action）；try 内嵌 try 1 个函数（`0x4ECB59`）；catch handler 内再 try 4 个函数（`0x40B510`/`0x412290`/`0x429460`/`0x43E9F0`，15 个 handler→tryLow 写入，`0x43E9F0` 有 24 个 try 块）；`[ebp-4]` 状态槽 816/817 函数有写、75/75 try 函数有写、2853 条写、guest 代码读取 0 次 [已核：eh-patterns §1.2.3–1.4]；
  - 共享元数据：94 个 FuncInfo 被 367 个函数共享（最多 21）；不能把 544 个 handler stub/20 个 `__catch$` 当一个 guest 函数入口各翻译一次 [已核：eh-patterns §0/§1.4]；
  - 异常对象/类型匹配依赖 **guest TypeDescriptor 名字**（`___TypeMatch` 用 `_strcmp`）和 guest CTA/PMD 数据，不是宿主 `type_info` [已核：rtti-exception §1.5]；
  - `std::exception_ptr`/`current_exception`/重抛在 guest 侧是 guest 对象（`__ExceptionPtr` 为 `0x54` 字节 guest 堆对象）；启动期 `_InitBadAllocException` **无条件**执行；`std::current_exception` 只在 PPL/错误路径条件出现；guest 当前异常状态在 PTD `+0x88/+0x8c/+0x90/+0x94/+0x98` [已核：rtti-exception §1.4–1.5；tls-lifecycle §1.4.2]；
  - `EHFlags` bit0 / `/EHs` vs `/EHa` 语义、foreign exception 入口与 `HT_IsStdDotDot` 的 catch-all 区别 [已核（数据）/推断（语义）：eh-patterns §1.2.7；seh-bridge §1.6]。

- **SEH4**：39 个 C 风格 SEH4 帧 = 38 个 `__SEH_prolog4` 调用 + 1 个 inline 帧（`__IsNonwritableInCurrentImage` `0x505240`）；39 个 scope table；47 条 scope record = 14 条非零 filter（`__except` 形状）+ 33 条 filter=0（`__finally`/cleanup 形状）；共享 handler `0x4F1290`（无 `_except_handler4` 符号）；全部在 CRT/STL/ConcRT，无业务 `sub_*` 自有帧；`___tmainCRTStartup` 的帧包住 `_WinMain` 调用；`__except1`/`__except2` 是 FP 数学 helper，不是 filter [已核：seh-bridge §1.7–1.9]；
  - scope table 遍历、filter 返回值（负/0/正）、enclosing level 链、状态（`[ebx+0xC]`）、cookie/establisher 处理、`_EH4_LocalUnwind`/`_EH4_TransferToHandler`/`_EH4_GlobalUnwind2`、`0x4F1290` 对 `0xE06D7363` 的 C++ 异常对象析构钩子，以及 14 个 filter 的语义（AV/非法指令/FP/`__XcptFilter`/恒真/terminate/CLR 码）[已核：seh-bridge §1.9.2–1.9.4]；
  - SEH4 的正常的 prolog/epilog 在任何调用都执行、filter/handler 只在异常时执行；33 条 cleanup 记录在异常展开时由 handler 处理，正常返回是否走 epilog 清理依函数体代码 [已核：seh-bridge §1.9.6]；
  - 若把 guest CRT 函数替换/改成 host 实现，必须保留或显式登记这些 frame 的 filter/cleanup 行为；若翻译它们，必须把这些 scope record 映射到 host 的清理/捕获/过滤器路径 [推断]；
  - guest `fs:[0]`/scope table/`_EXCEPTION_POINTERS` 是 guest x86 语义；不能拿宿主 Windows 的 SEH/TEB/`_except_handler4` 当 guest 语义来源，macOS arm64 更没有 SEH [已核：seh-bridge §1.9.7]。
- **异常跨帧/跨边界**：host unwinder 沿所有生成函数（有/无 EH 元数据的帧）及 shim/回调边界展开；异常对象、catch 副本、清理动作在正确时点执行；所有生成函数带宿主展开信息 [口径：技术方案 §1.6/§1.8；实现成本见 §3]。
- **两端同等**：win64（宿主 MSVC ABI）和 macOS arm64（宿主 Itanium/libc++abi）都作为目标；差异只在宿主实现层，guest 可见合同相同 [已核口径：context.md]。

### 1.2 本 slice 包含

| # | 包含项 | 说明 |
|---|---|---|
| 1 | guest EH 元数据解析与清点 | FuncInfo/UnwindMap/TryBlockMap/HandlerType/ThrowInfo/CTA/CT/TypeDescriptor 名字、prologue 识别、函数↔FI、shared parent、throw 点分类 |
| 2 | CFG/状态恢复与 try 区域结构化 | `[ebp-4]` 状态槽、状态写数据流、try 范围恢复、handler funclet 入口、嵌套/same-frame 结构 |
| 3 | EH 映射生成 | `throw`/catch/cleanup 的 host C++ 生成；handler 内联/续延；prologue/epilogue 丢弃；状态槽映射 |
| 4 | 异常对象/类型匹配/生命周期 | guest 对象复制、catch-by-value 物化、copyFunction、pmfnUnwind 析构、CTA/TypeDescriptor 匹配、adjectives、simple/PAD 类型 |
| 5 | rethrow / 嵌套 / 同帧 cleanup+catch / handler 出口 | active exception、共享 call 点 dual-use、handler 出口分类、函数级/ try 级 guard |
| 6 | SEH4 帧 | 39 帧/47 record 的 scope/filter/handler/cleanup 映射、handler `0x4F1290` 语义的等价实现或 host 化、prolog/epilog 去除；**不含**产生硬件 fault record 的捕获 |
| 7 | `exception_ptr`/guest EH 运行时对象 | `__ExceptionPtr`/`current_exception`/rethrow 的 guest 对象模型；PTD 异常字段同步或替换；启动期 `_InitBadAllocException` |
| 8 | 双平台 host ABI/运行时适配 | MSVC x64 与 Itanium/AAPCS64 下的 try/catch/unwind、shim 回调、异常边界、编译验证 |
| 9 | 测试/探针/文档 | 两平台最小夹具、EH 模式矩阵、边界/偏差文档；不做产品验收 |

### 1.3 本 slice 不包含（边界）

- **硬件 fault 捕获与 `_set_se_translator` 桥**（`cost-fault`）：AV/FP/非法指令/除零/栈溢出等的捕获、guest x86 `EXCEPTION_RECORD`（0x50）/`CONTEXT`（0x2CC）合成、故障点→guest EA 映射、安全点、per-thread translator 调用、`SE_Exception`（828 B）构造。**本 slice 只包含：translator 作为普通 guest 函数被翻译后，其 `__CxxThrowException` 变成 host throw 后，`catch(SE_Exception)` 的类型匹配、对象拷贝/析构、handler 执行与展开** [推断/边界]。
- **基础翻译器**：函数/CFG 框架、ABI 签名推断与 host lowering、函数地址表、guest 内存 helper、4G arena、栈机制（host 栈在 arena）本身的开发与实验。本 slice 假定这些能力在场 [口径]。
- **RTTI 实现本身**：`___RTtypeid`/`___RTDynamicCast` 的实现、RTTI 数据结构/跨模块重定位；本 slice 只消费 guest TypeDescriptor 名字/CTA 做异常匹配。注意 `___RTtypeid`/`___RTDynamicCast` 自己带 SEH4 帧（AV filter），其 SEH4 处理在本 slice 的 SEH4 范围内，RTTI 函数实现不在 [已核：seh-bridge §1.9.3]。
- **栈机制实验**：stack-arena 的平台实验/协议；本 slice 依赖其结论（见 §6 的“异常不能跨手动栈切换”）。
- **线程/TLS shim 基础**：每 guest 线程 TEB/TLS/FLS、`_set_se_translator` 的 per-thread 状态基础设施本身；本 slice 只计 **EH 相关的 PTD 同步/对象模型**（E7）[推断/边界]。
- **AGERC 的 EH 与跨模块**：AGERC 延后；本 slice 只把“AGE↔AGERC 跨模块异常/同名 TypeDescriptor”列为未知（§6）[口径]。
- **产品级验收/存档运行/完全一致状态比较**：验收口径已定为“存档跑已知测试路径，不做完全一致状态比较”；本 slice 只含实现自测 [口径]。
- **整套 CRT/STL/ConcRT 重实现**：只有方案 C 的“替换 SEH4 帧所属函数”子选项会触及，单独列成本，不并入 A 的 50–90 人日。

### 1.4 “完整”的口径限制

- 本报告按 **语料中出现的形态全覆盖** 估价：即所有 817 个 EH 函数 / 544 个 FuncInfo / 39 个 SEH4 帧的**模式**都要有正确映射，不能因为“静态不可达”就静默跳过。函数级可达性裁剪会改变优先级/排期，但本报告没有按触发概率打折 [口径/推断]。
- 已核的“无基类/MI catch 样本”只是**当前语料**没有 handler 捕获非 primary CT；并不表示 CTA 没有基类项（27 个 TI 有 2–3 个 CT；CT 全部 `(mdisp,pdisp,vdisp)=(0,-1,0)`） [已核：eh-patterns §1.2.2/§1.2.7]。若将来出现新模块（AGERC）或新数据，通用 CTA/PMD 匹配成本需另计。
- 本报告没有把“旧 AOT 的 SEH 状态机”当作可复用实现；理由见 §5.3。

---

## 2. 实现方案选项（只列事实/代价，不裁决）

### (a) 把 guest EH 元数据翻译成 host C++ try/catch/landing pad/RAII/cleanup（保留/替换 guest EH 运行时）

**总体形态**：翻译期读 `FuncInfo`/`TryBlockMap`/`HandlerType`/`ThrowInfo` 等；生成的 host C++ 用 `try`/`catch`（或等价 landing pad）表达 guest 的 try/catch，用 RAII/清理路径表达 UnwindMap action，用 host unwinder 逐帧展开。`__CxxThrowException` 调用点改成 host `throw`（携带 guest 对象 handle/类型描述）；guest `__CxxFrameHandler3`/`RtlUnwind`/guest `fs:0` 链不再按指令执行。

**a1. 宿主编译器/运行时完全替代 guest EH 运行时**
- 做法：`throw_guest` 构造统一 host 异常。形态之一是统一 `GuestThrow` + 手工按 guest TypeDescriptor/CTA 匹配；另一种是用合成宿主类型/宿主 RTTI（与方案 §1.9“翻译器不以 C++ 类型布局为输入”冲突，且两端 `type_info`/名称不同，见 rtti-exception §1.7）。
- 代价：即 §3 的 E1–E9；完整集约 **50–90 人日**（含 SEH4 翻译，不含整套 CRT 替换）。
- 事实/风险：
  - host C++ 语言级 try/catch、RAII、rethrow、嵌套 try 在两个宿主都可表达 [推断；原型已验证源码级形态，未验证生成物/双平台]；
  - host 编译器只能接受**结构化** `try` 作用域；guest 的 try 范围必须由状态槽+CFG 恢复，若不结构化则需 CFG 重构/函数切分/手写 landing pad 级方案（§6）；
  - 不能使用 host `type_info` 代替 guest TypeDescriptor/CTA；类型匹配必须手工实现，两端一致 [已核：rtti-exception §1.7]；
  - 异常对象/拷贝/析构必须显式按 guest `ThrowInfo.pmfnUnwind`/`CT.copyFunction`（或 guest helper）做，不能依赖宿主异常对象 [已核：eh-patterns §1.2.5；rtti-exception §1.5]；
  - `catch(...)` 的 guest 语义不等于宿主 `catch(...)`：guest 81 个 `EHFlags=0`/`adj=0` vs 13 个 `HT_IsStdDotDot`；Windows `/EHa` 与 macOS 无 SEH 差异 [已核：eh-patterns §1.2.2/§1.2.7]；
  - 需要替换/拦截 guest EH 运行时函数与 fs:0 机制；374 个 throw 点（86 hidden）、20 个 `__catch$`、78 个 chunk-only handler stub、110 个 `__EH_prolog3*` 等必须全部覆盖（§6）。

**a2. host EH 负责帧遍历/catch/cleanup，但保留部分 guest EH helper 作为翻译后的 guest 代码**
- 做法：仍由 host unwinder 展开、host try/catch 承载结构化捕获，但 `___TypeMatch`、`__BuildCatchObject`/Helper、`___DestructExceptionObject`、`__ExceptionPtr*` 等按 guest 代码翻译后作为普通 guest 函数调用；host throw 携带 guest 异常记录/对象句柄。
- 事实/代价：guest helper 的语义代码已经在镜像里，翻译它们可减少“重新实现 copy/dtor/match 规则”的逆向风险（尤其 `__BuildCatchObject` 的分支未完整逆向、55/65 copyFunction、26/35 dtor）；但需要 host 异常对象↔guest `EHExceptionRecord`/ThrowInfo/PTD 的桥、guest helper 调用 ABI、异常对象生命周期归属，以及与 SEH4/C++ 异常码路径的衔接。估计总成本与 a1 **同量级**（约 ±5 人日的低置信度差异，不作为独立结论），不会因“保留 helper”自动便宜 [推断/估]。
- 风险：guest helper 在目标里依赖 guest EH 状态/PTD（`__ExceptionPtr::_CurrentException` 读 `+0x88/+0x90`）；host throw 不会自动写入 guest PTD（§6/E7）；保留哪些 helper、替换哪些必须明确，否则两端状态分裂。

**a 的通用风险（不依赖 a1/a2）**：
- **结构化/landing pad 生成**：低层 C++ 的 `goto`/`switch` CFG 与 `try` 作用域的组合、编译器对 landing pad/异常表的控制、代码重复与优化后的行为；两端编译器（win64 MSVC/clang-cl、macOS Apple Clang）未做生成物实验 [待核]。
- **跨 shim/回调**：host unwinder 需穿过 shim 帧；shim 函数必须有可展开信息，不能有 `noexcept`/`extern "C"`/`catch(...)` 把 guest 异常截断；guest 异常与 host 内部异常要隔离 [推断]。
- **栈在 arena**：异常不能跨手动栈切换（macOS 实测 exit 134；win64 待测）；若最终 host 栈不在 arena 或存在手动切换点，跨帧 EH 不成立（§6）[已核/macOS；推断/win64]。

### (b) 用自实现 guest EH 运行时替代/部分替代 host EH

**形态 1：翻译 guest EH 运行时函数并继续走 guest x86 `fs:[0]`/SEH 链**
- 做法：翻译 `__CxxThrowException`/`___CxxFrameHandler3`/`FindHandler`/`CallCatchBlock`/`RtlUnwind`/`___FrameUnwindToState` 等 guest 运行时，由 guest 代码自己查 FuncInfo、走 fs:0 链、写 CONTEXT、跳续延；宿主只做 `RaiseException`/`RtlUnwind` 两个 OS 原语（这正是旧 AOT 的形态）[已核：eh-patterns §1.6；seh.h 头注]。
- 代价/结构冲突：新 lift 已决定“无 guest ESP/EBP/逐帧寄存器状态、host 栈在 arena、不维护 guest SEH 链”（技术方案 §1.3–§1.6/§1.8）[已核口径]。要让 guest 运行时沿 guest 调用链展开，需要重建/保留 guest 栈帧/ESP/EBP/异常记录/续延目标，或建立影子栈；这会反过来引入方案想消除的“物化/平行栈/逐帧续接”成本。**自研/翻译这一整层的量级至少为 A 的一个大包级增量**；估计总计 **约 80–150+ 人日，低置信度**（含 A 的元数据/映射基础 + 自研 unwinder/帧链/续接；若完整模拟 guest fs:0/ESP/EBP 与逐帧不返回跳转，可能更高）[估/推断]。
- 与 `stack-arena` 的关系：异常跨手动栈切换实测失败；若为 guest EH 保留额外栈/切换点，会增加这一失败面 [已核/macOS]。
- 与 cost-fault：旧模型依赖 guest `RaiseException`/`RtlUnwind`；成本主要落在本方案自身，不是 cost-fault 能分摊的。

**形态 2：自研 host EH 运行时（不依赖宿主编译器的 landing pad）但保留 guest 元数据语义**
- 做法：自己在生成代码里维护异常状态、异常表、handler 搜索、帧展开；仍需为每个生成函数产出 unwind 描述、处理 C++ 对象清理、跨帧跳转。
- 代价：重复宿主编译器/unwinder 已做的零成本异常表、栈展开、landing pad；同时失去 host 编译器对优化/ABI 的处理；与 a1 相比多出 unwinder/表/调度器一整块。**总成本同量级高于 A，低置信度** [估/推断]。
- 事实：guest 的 `nIPMapEntries=0`、状态由代码写，不接受 IP→state 表；x86 的 IP map 是 NYI [已核：eh-patterns §1.4]；自研运行时还得处理状态写数据流，不能直接查状态。

**形态 3（混合）**：普通 C++ 异常走 host EH，硬件/foreign 异常走 guest SEH 链（或反过来）。这不是“更便宜”的简单选项：两条路径共用 `fs:0`/异常对象/析构/`exception_ptr` 语义时，谁拥有 active exception、谁调 `___DestructExceptionObject`、谁处理 SEH4 filter 需要明确，且仍要处理 guest 帧链或 translator；**本报告不给独立总估，风险为两者之和** [推断]。

### (c) SEH4 帧：翻译成 host EH/cleanup vs 替换相关 CRT 函数

#### c1. 把 39 个 SEH4 帧翻译成 host EH/cleanup（A 的一个子项；不裁决）
- 做法：对每个 `__SEH_prolog4`/inline 帧，按 scope table 恢复 scope/enclosing level/状态；把 filter 函数（guest code）和 handler funclet 作为 guest 函数/代码调用；`__finally`/cleanup 形状映射到 host unwinder 的清理路径；把 `0x4F1290` 的 scope 遍历/filter 返回语义/处理结果变成 host 异常处理或运行时调度；prologue/epilogue 的 fs:0/cookie/栈重排丢弃。正常路径的 guest 代码保持不变。
- 代价：**约 6–12 人日**（E6；不含 AV/FP 的硬件捕获），见 §3。若只做 33 条 filter=0 cleanup record，约 5–9 人日。
- 风险/事实：
  - 14 条非零 filter 中，`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 直接检查 AV（`0xC0000005`）/非法指令；`__callthreadstartex`/`___tmainCRTStartup` 用 `__XcptFilter` 检查 FP/signal 码；`___FrameUnwindToState`/`CallCatchBlock` 检查 CLR 码/异常规格；`__ArrayUnwind`/`___FrameUnwindToState` 在 C++ 码上 terminate [已核：seh-bridge §1.9.4]。**这些检查依赖 cost-fault 生成正确 code/flags 的 record**，本 slice 只实现 filter 的映射与执行。
  - `0x4F1290` 在 `ExceptionCode==0xE06D7363` 时调用 `__IsNonwritableInCurrentImage`（它自己有一个 inline SEH4 帧）与 `___DestructExceptionObject`；若 host EH 替换 guest EH 运行时，host throw 并不产生 guest OS 码 0xE06D7363，必须决定这个钩子由谁以何种方式等价执行，避免异常对象漏析构或双重析构 [已核：seh-bridge §1.9.2；推断]。
  - SEH4 的 33 条 cleanup 与 guest C++ EH 的 UnwindMap 清理是**两套**清理机制；在同一个 guest CRT 函数里两者可能都作用于异常展开（例如 `___DestructExceptionObject`、`CallCatchBlock` 自身都是 C++ EH runtime 函数且带 SEH4 帧）[已核：seh-bridge §1.9.3；推断]。若 host EH 运行时替换了这些 C++ EH 函数，它们的 SEH4 帧是否还存在/是否还需运行，必须先定归属，否则可能重复或跳过清理。
  - SEH4 帧所属函数多数在 CRT/STL/ConcRT；业务 `sub_*` 没有 SEH4 帧，但业务调用 `_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast` 等会进入这些帧，故不能当作“只在 CRT 启动时”处理 [已核：seh-bridge §1.9.6]。

#### c2. 替换相关 CRT 函数（消除 SEH4 帧，而不是翻译帧）

用户点名的函数与“替换”代价（**仅当此路线被选；多数不属于 EH slice 的成本中心**）：

| 函数/组 | SEH4 角色/说明 | 替换成本 [估] | 风险 / 归属 |
|---|---|---|---|
| `___tmainCRTStartup` | 启动链 SEH4 帧（prolog `0x4EDA78`）包住 `_WinMain` 调用；filter `0x4EDBA0`→`__XcptFilter` | 3–8 人日（整个启动/CRT 启动，主要归启动/CRT slice） | 不是纯 EH 成本；替换后该帧消失，但启动初始化/atexit/`__cinit`/静态对象需等价；本 slice 只计其帧的翻译/去除（E6 的一部分） |
| `_setlocale` | SEH4 3 条 cleanup record | 3–6 | locale 语义+重入/锁；高耦合 |
| `__setmbcp` | SEH4 1 条 cleanup | 2–4 | MB 状态/线程局部；locale 组 |
| `___updatetmbcinfo` / `___updatetlocinfo` | 各自 SEH4 cleanup | 各 1–3 | 同 locale/mb 组 |
| `_printf` | SEH4 1 条 cleanup | 4–8 | 格式化语义、locale、guest Win32 输出（shim）；高 |
| `_fflush` | SEH4 cleanup | 1–3 | 依赖 stdio 层 |
| `_fclose` / `_fcloseall` / `__write` / `__commit` / `__close` / `__lseeki64` | SEH4 cleanup 记录 | 整组 8–16 | 文件/句柄语义与 guest Win32 shim 对接；高 |
| `___RTtypeid` / `___RTDynamicCast` | SEH4 frame 的 filter 检查 AV | 不在本 slice（RTTI slice 实现）；SEH4 帧/AV filter 协调 1–2 | 若替换为 host helper，AV→handler 的 SEH4 语义需另做；若翻译，必须处理其 SEH4 帧。两头都须裁决 [已核/推断] |
| `__ArrayUnwind` | C++ EH runtime 一部分，SEH4 cleanup；`eh vector` ctor/dtor 调用 | 1–3（EH runtime 等价） | 与 E4/E7 的 runtime 替换共享，不重复计 |
| `___DestructExceptionObject` | EH runtime + SEH4 filter（第二参数/异常对象析构） | 1–2 | 与 `0x4F1290` 钩子、E4 生命周期相关 |
| `___FrameUnwindToState` | EH runtime + SEH4 2 records | 1–3 | 状态机/unwind 语义 |
| `CallCatchBlock` | EH runtime + SEH4 2 records | 2–4 | catch 调度/PTD `+0x20C` |
| `___BuildCatchObjectHelper` / `___BuildCatchObject` | EH runtime + SEH4 filter | 2–4 | copy 规则未完整逆向 |
| `type_info::_Type_info_dtor` | SEH4 cleanup | 1–2 | RTTI/对象模型；归 RTTI 附近 |
| `__IsNonwritableInCurrentImage` | inline SEH4 frame；检查地址是否可写（被 0x4F1290 调） | 1–2 | 需保持其异常/返回值语义；与 `0x4F1290` 钩子交互 |
| `terminate` / `_inconsistency` | SEH4 filter 恒真；abort/清理路径 | 0.5–2 | 终止策略；host/C++ 边界 |
| `__initptd` / `_freefls` / `__callthreadstartex` / `_flsall` / `__mtinitlocknum` / `___lock_fhandle` | 线程/FLS/锁/线程启动的 SEH4 cleanup | 整组 4–9（多数归线程/TLS/CRT slice） | 线程生命周期；当前 AOT 的 FLS callback 丢弃等已在此面 |
| `_doexit` / `__onexit` | 退出/atexit SEH4 cleanup | 2–5 | 启动/退出 slice |
| `___set_fpsr_sse2` / `_raise` | SEH4 filter 检查 AV/非法指令；`_raise` 信号/错误路径 | 2–4 | FP/信号；与 cost-fault、FP slice 接壤 |
| `Concurrency::details::ContextBase::DetachStealers` / `WorkQueue::TryToSteal` | ConcRT SEH4 cleanup | 5–12（若要替换整个 ConcRT 路径） | ConcRT/UMS 本就不在正常路径支持范围；重实现风险高 |
| `eh vector constructor/destructor iterator'` | SEH4 cleanup；C++ 异常/`__ArrayUnwind` 路径 | 1–3 | 与 E4 的对象数组清理相关 |

- 上述“整组替换”若全部执行，**在 A 之上由本 slice 承担的部分**额外 **约 30–70 人日**，且很大部分落在**其他 slice**（启动/CRT、线程/TLS、RTTI、FP、ConcRT）；**不是** C++ EH 翻译成本的替代项，且仍要完成 E1–E5/E7 [估/推断]。
- 口径说明：表中每行是该函数**单独替换的全成本**（可能已包含在 A 的 EH runtime 替换或其他 slice 内）；把整张表直接相加会得到明显高于 30–70 的数字，因为跨 slice 成本被重复计入。30–70 是“扣掉 A 已覆盖的 EH runtime 替换 + 其他 slice 本来要做的启动/线程/RTTI/FP/ConcRT 工作”后，本 slice 为消除剩余 SEH4 帧而额外承担的粗略量级 [估]。
- 单独替换 `_setlocale`/`_printf`/`_fflush`/`__setmbcp` 等会引入“guest CRT 可观察行为”的保真问题（locale/格式化/stdio），风险高于翻译它们的 SEH4 frame（c1）[推断]。
- 替换 `___RTtypeid`/`___RTDynamicCast` 会把它们的 SEH4 AV filter 一起拿掉；需要在 RTTI/SEH4 边界明确“AV 在这些函数内是否还要进对应 handler”，否则是显式行为差异 [推断]。

#### c3. 混合路线
- 翻译 39 个 SEH4 帧的大部分（尤其 stdio/locale/ConcRT 的 scope record），只把 C++ EH runtime 内部 helpers（`CallCatchBlock`/`__BuildCatchObject*`/`___FrameUnwindToState`/`__ArrayUnwind`/`___DestructExceptionObject` 等）按 host runtime 替换/重写，从而同时消掉它们自己的 SEH4 帧。成本 = E6 + E4/E7 的 runtime 部分（没有额外的大头）；需明确清理顺序与 double-free 风险 [推断/估]。本报告不裁决 c1/c3 哪个优先。

### (d) 方案对照（只列事实/代价，不排序）

| 维度 | A1（host EH 全替换） | A2（host EH + 保留部分 guest helper） | B（自研/翻译 guest EH 运行时） | C2（替换所有 SEH4 帧所属函数） |
|---|---|---|---|---|
| 与方案 §1.3–§1.6 的一致性 | 高 | 中（依赖 helper 的 guest EH 状态） | 低/需改方案（需 guest 帧链/ESP/EBP） | 高但属于 CRT/STL/ConcRT 重写 |
| 额外总成本 [估] | 50–90 人日 | 同量级（±5，低置信度） | 80–150+ 人日，低置信度 | A 之上 +30–70（且仍需 A 的 EH 翻译） |
| 主要成本中心 | CFG 状态恢复/结构化、SEH4、对象模型 | 桥接/PTD/运行时代码 | 自研 unwinder/帧链/续接、guest 运行时状态 | 大量 CRT/STL/ConcRT 语义重写 |
| 与 cost-fault 关系 | 还需要 cost-fault 提供 fault/translator；SEH4 filter 需要记录 | 同左，更多 guest 状态桥 | 依赖 guest `RaiseException`/`RtlUnwind` 原语与 fault 捕获 | SEH4 filter 随 CRT 函数一起消失，需在 host 替换中重新给语义 |
| 主要风险 | CFG 不可结构化、handler 出口、异常对象细节 | guest/host 状态双轨、PTD、类型匹配归属 | 与“无 guest ESP/EBP/host 栈”冲突、异常跨手动栈切换（已实测失败） | 语义保真、跨 slice 依赖、范围失控 |

---

## 3. 工作分解与成本

> 人日口径：单工程师，含实现 + 自测；不含产品验收/跨组集成等待；增量起点是“新 lift 基础设施可用”（§1.3/§5.1）。**范围低界是乐观（模式都已清楚、CFG 全可结构化、无隐藏语义），高界包含一般化/硬化/双平台自测；不要把低界当排期承诺。**

| 包 | 内容 | 低 [估] | 高 [估] | 依赖 | 主要风险/未知 |
|---|---|---:|---:|---|---|
| **E1 元数据解析/清点** | `FuncInfo`（magic `0x19930522`）、`UnwindMap`、`TryBlockMap`、`HandlerType`、`ThrowInfo`/CTA/CT、TypeDescriptor 名字；707 标准 + 110 `__EH_prolog3*` 识别；函数↔FI、shared parent；374 throw 点/86 hidden/4 dual-use；20 `__catch$` | 4 | 6 | PE/语料解析；已有 `.tmp` 原型脚本可参考 | hidden/chunk 口径；shared FI 多父函数；`__EH_prolog3*` 变体（95/11/3/1）；`EHFlags`/`HT_IsStdDotDot` 数据关联；解析脚本→生产解析器 |
| **E2 CFG/状态恢复与结构化** | `[ebp-4]`/注册节点 +8 状态槽定位；CFG + 状态数据流；2853 条写（2279 imm / 574 reg-other）；6 个 try 函数需常量传播；try 范围由状态区间恢复（`nIP=0`）；handler/cleanup funclet 入口；try-in-try / catch-in-handler；shared chunk 逐父函数 | 8 | 14 | 基础 CFG/IR；函数边界 | 不可规约/非结构化区域；寄存器状态写的全量定性；handler 入口不是普通 CFG 边；75 try/108 TBM；4 个函数 catch 内 try（15 handler→tryLow）；shared FI 94/367 |
| **E3 EH 映射生成** | throw 点→host throw；108 TBM→host try/catch（或 landing pad）；146 handler（typed/catch-all）内联/续延；1464 UnwindMap action（1463 唯一地址）→RAII/清理；函数级与 try 级 guard；prologue/epilogue/fs:0 丢弃；状态槽映射；handler 出口分类 | 10 | 17 | E1/E2、ABI/函数表、host C++ 编译器 | 生成物结构化；handler funclet 与函数体关系；42/146 已知续延、104/146 出口未分类；同帧 cleanup+catch 14/16；`__EH_prolog3*`；共享 chunk 不能独立成入口；host 编译器 landing pad 控制 |
| **E4 异常对象/匹配/生命周期** | `throw_guest` 对象复制/存储；CTA/TypeDescriptor 名字匹配（11 类型/52 handler）；adjectives（0/8/9/64）；21 try 块 typed+catch-all；44 按值/8 引用/5 const 引用；`copyFunction` 55/65；`pmfnUnwind` 26/35；`__BuildCatchObject` 规则；catch 对象槽/dtor；19 `__TI2PAD` 简单 throw；27 个 TI 多 CT | 6 | 10 | E1/E3；guest RTTI 数据（RTTI slice）；`__BuildCatchObject`/`___DestructExceptionObject` 语义 | copyFunction/`__BuildCatchObject` 未完整逆向；catch-by-value dtor 样本；CTA 基类项/PMD（无 handler 样本）；对象生命周期（thrown/catch 副本/PTD `+0x98`）；double-dtor 与 SEH4 钩子 |
| **E5 rethrow/嵌套/同帧/handler 出口** | 44 零参数 call + 4 jmp 共享 call 点（≥48 路径；4 dual-use）；active exception/rethrow 状态；嵌套 try（1+4 函数）；同帧 cleanup+catch（14 函数/16 try）；22 个 try 函数含非空 action；handler `__EH_epilog3`/共享 rethrow/新 throw 出口 | 4 | 8 | E1–E4；host 异常状态 | 共享 call 点 typed/rethrow 按路径拆分；handler 出口 104 未分类；catch-in-handler 需把 handler 当新入口继续状态数据流；`_WinMain` 的 try 从 `0x4BB51C` 开始（主循环调用之前）；函数级 guard 覆盖异常离开本帧 |
| **E6 SEH4** | 39 帧/47 record（14 filtered + 33 cleanup）扫描与映射；prolog/epilog/fs:0/cookie 去除；0x4F1290 scope 遍历/状态/enclosing/filter 返回/handler transfer；14 filter 的 guest 代码调用与判定；正常路径清理；`0xE06D7363` C++ 对象析构钩子；`__IsNonwritableInCurrentImage` 内联帧；与 guest C++ 帧的清理/析构归属 | 6 | 12 | E1/E2/E3、cost-fault（AV/FP 记录）；启动/CRT 翻译或替换 | `0x4F1290` 语义复刻；14 filter 的 AV/FP/CLR/terminate 分支；SEH4 与 guest C++ EH 两套清理；frame 所属函数是否保留；`tmainCRTStartup` 帧常驻；normal path vs exception path |
| **E7 `exception_ptr`/guest EH 对象/PTD** | `__ExceptionPtr`/`_InitBadAllocException`（启动无条件）；`current_exception`/重抛（PPL 条件）；PTD `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 同步或替换；`_CurrentException`/`_RethrowException`；跨线程对象；线程退出清理 | 4 | 8 | TLS/线程 slice（PTD/FLS）；RTTI 数据；E3/E4/E6 | host throw 不自动写 guest PTD；若保留 guest `__ExceptionPtr`，启动/析构路径要可运行；PPL 错误路径可达性；exception_ptr 对象生命周期/引用计数；`_InitBadAllocException` 失败路径 |
| **E8 双平台 host ABI/运行时** | win64（MSVC x64/clang-cl）与 macOS arm64（Itanium/AAPCS64）的 try/catch/unwind 验证；shim 回调/跨帧异常；编译 flags（异常开启、`noexcept`/`extern "C"` 边界）；异常表/landing pad；两端自测 | 3 | 6 | 基础 ABI/函数表/栈机制；宿主工具链 | 两端编译器生成/展开差异；host 栈在 arena 的 EH 展开（win64 未实验）；跨 shim 展开；异常穿过 host 回调；同一 guest 语义两端一致 |
| **E9 测试/探针/文档** | 两平台最小夹具；EH 模式矩阵（cleanup-only、typed/catch-all、rethrow、同帧、嵌套、SEH4 cleanup/filter、exception_ptr、无故障对照）；生成物 unwind 探针；偏差/边界文档 | 5 | 9 | 所有实现包 | 无 oracle；不能只测源码级原型；需要真实 guest 函数/模式样本；SEH4 需注入异常；win64 设备实验成本 |
| **合计** |  | **50** | **90** |  | **点估 65–75；置信度中低** |

### 3.1 包间依赖（影响排期）

- E1 → E2 → E3/E4/E5/E6 是主线；E2 的 CFG 输出同时被 E3（try/catch 定位）、E4（handler 槽）、E5（嵌套/same-frame）、E6（scope 状态）使用 [推断]。
- E3/E4/E5 与 ABI 签名/函数表强耦合：handler funclet、cleanup action、guest `__BuildCatchObject`/`___TypeMatch` 调用都要按 guest ABI 调用；这些包**不重估** ABI 签名推断本身 [口径]。
- E6 的 AV/FP filter 依赖 cost-fault 的 record；E6 的 cleanup/filter 对纯 C++ 异常路径可在 cost-fault 之前先做（用注入异常自测）[推断]。
- E7 与线程/TLS/PTD slice 强耦合：`_set_se_translator` per-thread（PTD `+0x80`）属 translator/PTD 面；本 slice 计的是 `+0x88` 等异常字段与 `__ExceptionPtr` 对象模型 [推断]。
- E8/E9 需要两端验证；不能把 win64 或 macOS 任一端的实验结果外推另一平台 [已核口径]。

### 3.2 没有计入本表的工作

- 硬件 fault 捕获、guest CONTEXT/ER 合成、`_set_se_translator` 安装/调用/`SE_Exception` 构造（cost-fault）[口径]。
- 基础翻译器及其函数边界/CFG 框架、ABI 签名推断/host lowering、栈机制实验、RTTI 实现、函数地址表/shim [口径]。
- 整套 CRT/STL/ConcRT 重实现（方案 C2；另算 30–70 人日且跨 slice）[估]。
- AGERC 跨模块与 EH 语义 [口径]。
- 集成、产品验收、存档路径回归、排期缓冲（建议排期另留 15–25%，未含在范围内）[估]。

---

## 4. 分阶段建议

> 阶段是成本/范围组合，供父级裁决。不是“必须按这个顺序”；依赖关系是事实。

### 4.1 最小可用集 M（约 30–55 人日，点估 ~40）

**目标**：让目标中占绝大多数的 C++ EH 结构化模式可正确翻译与运行，覆盖正常/错误路径上的 cleanup-only 与常见 typed catch；不对 SEH4/`exception_ptr`/通用 CTA 做完整支持。

| 子包 | 内容 | 低 | 高 |
|---|---|---:|---:|
| E1 | 元数据解析（全部 EH 函数/throw 点清点） | 4 | 6 |
| E2（子集） | 状态槽 + CFG + 状态区间恢复；try 区域结构化（不要求全量一般化） | 6 | 11 |
| E3（核心） | throw→host throw；typed/catch-all；cleanup RAII/guard；函数级/try 级清理；prologue 去除；已知 handler 续延 | 8 | 14 |
| E4（语料形态） | 11 种 typed 类型、adjectives、按值/引用/const；按当前 CTA/`copyFunction`/`pmfnUnwind` 的已知样本；catch 副本；19 PAD | 4 | 8 |
| E5（子集） | rethrow（含 dual-use 路径）+ 同帧 cleanup+catch；嵌套先 abort/不支持 | 3 | 6 |
| E8（基础） | 两端最少编译/自测 | 2 | 4 |
| E9（子集） | 夹具/探针/文档 | 3 | 6 |
| **合计** |  | **30** | **55** |

**M 明确包含的语义**：742 cleanup-only 函数；75 个 try 函数中结构化的 typed catch/catch-all；374 个 throw 调用点（含 hidden/chunk 形态）的 host throw（至少 payload 类型/对象）；44 个零参数 rethrow call 点 + 4 个 jmp 重抛；14 函数/16 try 块同帧 cleanup+catch；`__EH_prolog3*` 110 个；共享 FuncInfo 按父函数生成。
**M 不包含（需显式偏差/abort）**：
- SEH4（39 帧/47 record）——至少**不要静默跳过**；可先“忽略 scope record + 记录偏差/在受影响路径 abort”，或只做 33 条 cleanup（+5–9 人日）[推断/估]；
- `exception_ptr`/PTD `+0x88` 等同步——启动期 `_InitBadAllocException` 若保留 guest 代码，需至少保证其构造/析构路径可执行；`current_exception`/重抛错误路径可延后；
- 通用 CTA/base/MI/PMD（当前语料无 handler 样本，但 27 个 TI 有多 CT）；
- 嵌套 try（1 try-in-try + 4 catch-in-handler）与 104/146 handler 出口的完整分类（可对未支持模式 abort）；
- SEH4 的 AV/FP filter 语义（依赖 cost-fault）；
- 完整 CRT 替换。

**M 的风险**：M 不是“小版本”，它已经包含最难的 E2/E3 主线；如果 CFG 结构化失败，M 的上界不够。M 的 30–55 人日不能简单理解为“2/3 的完整集”。

### 4.2 完整集 F（约 50–90 人日）

在 M 上增加（粗增量约 20–35 人日）：

| 增量包 | 内容 | 低 | 高 |
|---|---|---:|---:|
| E2/E3 硬化 | 全量 try 区域结构化/异常 CFG 处理、handler 出口全部归类、边界/共享 chunk 一般化 | 4 | 5 |
| E4 一般化 | 通用 CTA（27 个多 CT）、base/PMD 规则（当前无 handler 样本）、copy/ctor/dtor 完整规则、生命周期 | 2 | 4 |
| E5 完整 | 嵌套 try/catch-in-handler、剩余 handler 出口、函数级 guard 的所有形态 | 1 | 3 |
| E6 | 39 个 SEH4 帧、scope/filter/handler/cleanup、`0x4F1290` 等价、`tmainCRTStartup` 帧；AV/FP 判定接 cost-fault | 6 | 11 |
| E7 | `__ExceptionPtr`/`exception_ptr`/PTD 字段同步/启动期/线程退出 | 4 | 7 |
| E8 | 双平台完整验证、shim/回调/异常边界 | 1 | 2 |
| E9 | 完整模式矩阵/文档/偏差登记 | 2 | 3 |
| **合计增量** |  | **20** | **35** |

（E6–E7 与 E2/E3 有少量重叠，完整集总范围按 E1–E9 表为 50–90；增量表是粗算，不与之逐项相加。）

### 4.3 哪些可以先用显式 abort/偏差顶住，以及后果

| 项 | 可先做的顶法 | 不做/偏差的后果 | 节省（[估]） |
|---|---|---|---:|
| SEH4 全部 scope/filter/cleanup | 生成时识别 39 帧，丢弃 prolog/epilog/scope record；或只保留 33 条 cleanup；异常展开时不做 SEH4 处理并登记偏差/在受影响路径 abort | C++ 异常穿过 `_printf`/`_setlocale`/`_fflush`/stdio/locale 等 CRT 帧时跳过 SEH4 `__finally` 清理；`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 内的 AV/非法指令不再由 SEH4 filter 接走；`___tmainCRTStartup` 的 `__XcptFilter` 过滤缺失。**错误路径语义不同**；正常成功路径大多不触发（但 RTTI/stdio 函数每次调用只执行 prolog/epilog，不执行 filter/handler）[已核：seh-bridge §1.9.6；推断] | 完整 E6 6–12（若只做 cleanup，约 5–9） |
| `exception_ptr`/PTD 同步 | 保留 guest `__ExceptionPtr` 对象/启动期代码（若翻译）；host throw 时不写 PTD `+0x88/+0x8c/+0x90/+0x94/+0x98`；`current_exception`/重抛在错误路径执行时 abort 或返回偏差 | `std::current_exception`（PPL `_TaskCollectionBase::_RaisedException` 条件路径）、`__ExceptionPtr::_CurrentException`/`_RethrowException` 语义错误；`__uncaught_exception`/异常规格/待析构链等 PTD 相关行为可能错；启动期 `_InitBadAllocException` **无条件**，至少其构造/atexit 析构不能被破坏 [已核：rtti-exception §1.4–1.5；tls-lifecycle §1.6] | 4–8 |
| 通用 CTA/base/MI/PMD | 只按 thrown 的 primary TypeDescriptor 名/CTA 主项匹配；`CTA>1`/非 `(0,-1,0)`/handler 捕获非 primary 类型时 abort | 当前语料无基类/MI handler，因此**现有** typed catch 可能不受影响；但 `std::bad_alloc` 的 CTA 有基类项（`std::exception`），若某 handler 捕获基类（当前 0 个）或未来 AGERC 出现基类 catch，会漏捕/错捕；多 CT 仅作存在性事实，不代表当前执行 [已核：eh-patterns §1.2.2/§1.2.7] | 1–3 |
| 嵌套 try / catch-in-handler | 对 5 个函数（`0x4ECB59` + `0x40B510`/`0x412290`/`0x429460`/`0x43E9F0`）的未支持模式在翻译期或运行时 abort | 这些函数的错误恢复路径不可用；`0x412290` 是主循环 `catch(SE_Exception)`、`0x43E9F0` 有 12 个 SE catch（错误显示/重抛）——错误路径会退化；正常成功路径可能不经 handler [已核：eh-patterns §1.2.3；seh-bridge §1.6.4] | 1–3 |
| 104 个未分类 handler 出口 | 已知 42 个 `mov eax,imm;ret` 续延直接支持；其余按出口形态分类；不认识的翻译期 abort/运行时 abort | 部分函数的 catch/cleanup 后继路径不可用；其中含 `__EH_epilog3`、jmp 共享 rethrow、新 throw 形态；因为很多是 CRT/STL/ConcRT（且 host EH 替换会移除部分），影响面需逐函数分类后才清楚 [已核：eh-patterns §1.4.3；推断] | 1–3 |
| 异常对象 copy/dtor（`copyFunction`/`pmfnUnwind`） | 只做 memcpy；不调用 guest copyFunction/dtor | 55/65 个 CT 有 copyFunction、26/35 个 TI 有析构；`std::bad_alloc` 按值 catch 的真实样本会析构 catch 副本，异常对象本身也可能由 `pmfnUnwind` 析构；漏掉会造成 guest 堆/资源/引用计数语义错误（不是仅在异常退出时）[已核：eh-patterns §1.2.5] | 不是零成本偏差、会改变语义；若只覆盖 memcpy 类型，可省一部分 E4 工作量（低置信度） |
| 不替换整套 CRT（C2） | 继续翻译/承载 SEH4 帧（= c1） | 若根本不处理 SEH4：见第一行；若替换 CRT 函数：成本与风险转嫁到启动/CRT、线程/TLS、RTTI、FP、ConcRT，且需保留 guest 可见语义 | 避免额外 30–70 人日，但必须做 E6 |
| 不实现硬件 fault/translator（cost-fault） | 所有硬件异常 abort/显式差异；`catch(SE_Exception)` 错误恢复不生效 | 目标 3 个函数 `0x412290`/`0x429460`/`0x43E9F0` 的 `catch(SE_Exception)` 错误恢复/重抛、错误文本显示不复现；worker 本就无 translator；`/EHa` foreign catch 语义不同 [已核：seh-bridge §1.6.4] | 不在本 slice（另估） |

### 4.4 阶段划分（只为排期，不裁决）

- **P0（可选，2–4 人日）**：双平台小探针——验证“真实生成物形状的 CFG + host try/catch/RAII + 跨回调展开”能被两端宿主编译器接受，且 unwind 表正确；现有原型（eh-seh）只证明了**源码级**映射形态，未验证生成器/两端宿主编译器 [已核：prototype eh-seh §6；待核]。该探针可降低 E2/E3 风险，不计入下方 50–90。
- **P1 = M**：30–55 人日（点 ~40），可先上线；SEH4/`exception_ptr`/嵌套给显式偏差。若要求“不能静默跳过”，至少加 SEH4 cleanup（33 条 record，约 +5–9）[估]。
- **P2 = F**：再 20–35（或按 §3 完整总表 50–90），完成 SEH4、`exception_ptr`、通用匹配、嵌套/handler 出口、完整双平台验证。
- **P3（可选，另算）**：是否用 C2 替换 CRT 函数；若选，额外 30–70 人日并跨多个 slice；本报告不建议也不反对，只给成本 [估]。

---

## 5. 估算依据/校准

### 5.1 增量基线（明确“不重估什么”）

本报告的成本是**增量**：

- **已有/假定供给**：低层 C++ 生成器（函数=host ABI 函数、`goto`/`switch` CFG、局部物化）、guest 内存/arena helper、函数地址表、ABI 签名/调用 lowering、host 栈在 4G arena（栈机制 slice 的成果）、RTTI 数据访问（TypeDescriptor/COL）、host 编译器的 C++ 异常支持、shim 框架与线程基础设施 [口径]。
- **不计**：基础翻译器、ABI 签名推断、栈机制实验、RTTI 实现、硬件 fault/translator 桥、AGERC、产品验收。
- **基线不是旧 AOT 的 EH 实现**：旧 `apps/emulator-lift/src/core/seh.*`（`seh.h` 196 行 + `seh.cpp` 630 行）实现的是 **guest 侧 SEH/C++ EH 的 `RaiseException`/`RtlUnwind` 两个 OS 原语**，头注明确“宿主不解析 FuncInfo/RTTI/TryBlockMap/HandlerType”，并把 RTTI/catch 对象拷贝/`__finally` 列为不做 [已核：eh-patterns §1.6；我读了 seh.h 头注]。它服务于“让 guest 自己跑 EH”，与“翻译期解析元数据 + host C++ EH”是两种模型；不能把它的行数/工作量当作新方案实现的比例尺 [已核/推断]。
- **旧 AOT 的 ABI 文档** `docs/03-emulator/aot-function-abi-design.md` 把“运行期解析 FuncInfo/TryBlockMap/HandlerType”列为非目标 [已核（eh-patterns §1.6 引用）]；也不是新方案基线。
- **原型 eh-seh**：验证了 4 个函数切片（`sub_401100`、`sub_4B5090`、`event::~event`、`_WinMain` 切片）+ translator 桥，13 组测试/68 个断言；但明确未做：通用 CFG/状态恢复（try 范围是手工的）、同帧 cleanup+catch、rethrow、基类/MI/PMD、copy/dtor、`exception_ptr`、SEH4、真实 fault [已核：prototype eh-seh §3.3/§5/§6]。它证明“形态可表达”，不能按比例推全量人日。
- **已有分析脚本**：`.tmp/redesign-verify/eh-patterns/ehmeta.py`、`structure.py` 等与 `seh-bridge/seh4map.py`、`seh4scan.py` 等已经能把元数据/SEH4 扫出来；本次复跑 `structure.py` 得到 `cleanup-only 742`、adjectives `{0:125,64:13,9:5,8:3}` 等，与已有报告一致 [已核-本次复跑]。这些是**分析脚本**，不是生产翻译管线代码；它们节省的是“发现/清点”时间，E1 的 4–6 人日仍按生产解析器/校验/诊断估，不按脚本行数估。

### 5.2 数据如何进入估算

| 事实/读数 | 对估算的作用 |
|---|---|
| 817 EH 函数/544 FI/75 try/108 TBM/146 HT/742 cleanup-only | 说明模式数量大但**生成规则可复用**；不是 817 次手工翻译；成本集中在规则与边界模式（E2/E3）[推断] |
| 374 throw 点（含 86 hidden）、4 dual-use jmp、20 `__catch$`、78 chunk-only handler stub、110 pro3 | 翻译期必须覆盖所有隐藏形态；漏一个可能直到运行期才暴露（E1/E3/E5）[已核] |
| 2853 状态写（574 非立即数）、6 个 try 函数需要常量传播、`nIPMapEntries=0` 544/544 | E2 的 CFG/数据流复杂度；状态范围恢复不是简单扫立即数 [已核] |
| 同帧 cleanup+catch 14 函数/16 try、嵌套 1+4 函数、15 handler→tryLow、`0x43E9F0` 24 try | E2/E5 的结构化/组合复杂度；比单纯 catch 更贵 [已核] |
| 146 handler 中仅 42 个续延形态已核、104 未分类；42 是出口样本不是全部 | E3/E5 的返工/边界风险；先分类再生成 [已核] |
| 35 ThrowInfo/65 CT；27 个 TI 多 CT；`copyFunction` 55/65；`pmfnUnwind` 26/35；无基类 handler | E4 不能只做 memcpy/主类型匹配；通用 CTA/PMD 当前无样本，可后置 [已核] |
| 39 SEH4 帧/47 records/14 filters/33 cleanup；14 个 filter 的语义表；`0x4F1290`；`tmainCRTStartup` 帧 | E6 的规模与 filter 分支；AV/FP 依赖 cost-fault；SEH4 与 C++ EH 清理归属 [已核/推断] |
| SEH4 全在 CRT/STL/ConcRT，无业务 `sub_*` 自有帧 | 降低“业务代码必须改”的范围，但业务进入这些 CRT 函数仍会执行其 prolog/epilog/frame [已核] |
| `_InitBadAllocException` 启动无条件；`current_exception` PPL 条件；PTD 字段 | E7 不能只看“业务是否直接调用”；至少启动期/析构要处理 [已核] |
| 原型只覆盖 4 函数 + translator，未覆盖 CFG/rethrow/SEH4/CTA/dtor | 不能把原型工作量线性放大；需要按包估 [已核] |
| 栈：arena 内同栈 EH 通过（30 checks/0 fail），但异常跨手动栈切换 exit 134（macOS） | E8/E6/E3 的结构性依赖；若栈机制最终回退/有切换点，成本上移 [已核] |
| 两端 ABI 不同（MSVC x64 vs Itanium）；guest 类型匹配不能用 host RTTI | E8 和 E4 的“手工匹配/无 host 类型”要求；不能用一端结果推另一端 [已核：rtti-exception §1.7] |

### 5.3 校准与置信度

- **范围宽是故意**：关键未知（CFG 可结构化性、`__BuildCatchObject` 规则、104 个 handler 出口、`0x4F1290` 等价、双平台生成物）在写报告时仍 [待核]，无法给出单点精确值。点估 65–75 人日只是**中位参考**，排期应看 50–90 的上半段并另加缓冲 [估]。
- **低/高界假设**：
  - 低界：基础 lift 已提供 CFG/IR 与栈/ABI；CFG 可结构化；异常对象规则可按已核元数据+少量逆向确定；SEH4 帧可直接映射；两端 host 编译器无阻碍；不做通用 CTA/PMD；仅做当前语料形态。
  - 高界：CFG 存在不可规约/需切分的区域；104 handler 出口需要大量逐类处理；`__BuildCatchObject`/copy/dtor 需要补充逆向；SEH4 与 guest C++ 清理归属导致额外设计；双平台/跨 shim 需要较多实验/返工；测试样本要覆盖更多组合。
- **不是承诺**：所有人日都是 [估]；没有构建/跑全量测试/commit。未根据“某台机器快/慢”调整；未计排期等待。
- **建议父级排期时**：在范围上界之外再留 15–25% 集成/验收/跨 slice 协调缓冲；若要求“完整语义”包含 C2 CRT 替换或 AGERC 跨模块，需另开预算 [估]。

---

## 6. 未核 / 会改变估算的因素

| # | 因素 | 事实/读数（截至 2026-12-17） | 对估算的影响 | 降风险需要 |
|---|---|---|---|---|
| 1 | **CFG 是否总可结构化** | 状态范围可由状态数据流恢复；但本 slice/报告只证明“可恢复性”，**没有做全量结构化可行性证明**；1 个 try-in-try、4 个 catch-in-handler、共享 chunk；`nIPMapEntries=0` [已核：eh-patterns §1.4.3/§2] | 若有不可规约区域，低层 C++ `try` 不能直接容纳，需 CFG 重构/切分/host landing-pad 级方案；E2/E3 可能上移，甚至改变架构 [推断] | 对 75 个 try 函数做全量 CFG+状态数据流 + 结构化试验；先在两个宿主编译器上验证生成形状 |
| 2 | **host 编译器是否允许所需 landing pad/状态区间控制** | 生成物是低层 C++（`goto`/`switch`）；原型是源码级手工改写，不是生成器产物；两端编译器未做生成物实验 [待核] | 编译器会合并 landing pad/重排代码/要求结构化 `try`；若无法精确控制，需要代码复制/函数切分/自研 landing pad；E3/E8 风险高 | 用真实生成形状的夹具在 win64/macOS 上编译并检查 `.pdata`/DWARF/LSDA、展开行为 |
| 3 | **catch 类型匹配用 guest TypeDescriptor** | 11 类型/52 typed handlers；`___TypeMatch` 用 `_strcmp`；CTA 65 个、27 个 TI 多 CT；所有 CT `(mdisp,pdisp,vdisp)=(0,-1,0)`；无基类/MI handler 样本；`type_info::name()` 未链接 [已核：eh-patterns §1.2.2/§1.2.7；rtti-exception §1.5/§1.6] | 若只按 primary 名称匹配，当前语料可能够用；通用 CTA/PMD/跨模块同名类型若需要则增加 E4/测试；不能用 host `type_info` [推断] | 明确支持范围（primary only vs 通用 CTA）；跨模块 AGERC 后续核 |
| 4 | **`/EHs` vs `/EHa`、foreign 异常** | `EHFlags` 0/1（FI 362/182，函数 508/309）；13 个 `adj=0x40` catch-all 全在 `EHFlags=1` 帧；81 个 `adj=0` catch-all 在 `EHFlags=0`；`/EHa` 下 catch-all 可接 foreign，macOS 无 SEH [已核：eh-patterns §1.2.7；seh-bridge §1.6.1] | 若完整模拟 foreign/SEH 交互，依赖 cost-fault 并增加 E6/E3 分支；若只支持 C++ 异常，必须登记 `/EHa` catch-all/foreign 的显式差异；宿主 `catch(...)` 不能直接充当 guest 语义 [推断] | 裁决支持范围；与 cost-fault 统一定义 foreign 路径；两端测试 |
| 5 | **异常对象 layout/生命周期** | `ThrowInfo` 16 B、CTA/CT 结构已核；`pmfnUnwind` 26/35、`copyFunction` 55/65；`__BuildCatchObject` 的完整分支未逆向；`__CxxThrowException` 不分配对象（对象由 thrower 栈/全局/guest 堆提供）；catch-by-value 真实析构样本 [已核：eh-patterns §1.2.5/§1.2.7；tls-lifecycle §1.4.2] | 若 capture/dtor/copy 规则复杂于已核，E4 上移；异常对象归属（谁析构、何时析构、与 SEH4 0x4F1290 钩子是否重复）可能引入设计成本 | 逆向 `__BuildCatchObject`/`__BuildCatchObjectHelper` 分支；在样本 `0x50C912`/`0x50CA1F` 上验证 |
| 6 | **SEH4 handler `0x4F1290` 的精确语义** | 共享 handler 399 字节；cookie/`GSCookieOffset`/`EHCookieOffset`、`[ebx+0xC]` 状态、`EnclosingLevel`、filter 返回值、`_EH4_*` 辅助；`0xE06D7363` 时调用 `__IsNonwritableInCurrentImage` + `___DestructExceptionObject`；14 filter 的语义表已读 [已核：seh-bridge §1.9.2–1.9.4] | 等价实现若遗漏 cookie/状态/enclosing/清理阶段，错误路径行为不同；host EH 不产生 guest 0xE06D7363 码时，析构钩子的归属可能让 E6 增加 2–5 人日或产生 double-dtor 风险 [推断] | 做 SEH4 handler 的字节级等价模型；在注入异常下验证 14 filter/47 record 的搜索/转移/清理；确定与 host C++ 异常对象析构的唯一归属 |
| 7 | **macOS 无 SEH / 两端 fault 语义** | macOS arm64 无 SEH/TEB；win64 有 SEH 但不能拿宿主 CONTEXT/SEH 当 guest 语义；`_set_se_translator` 是 guest code；39 帧的 AV/FP filter 依赖硬件 record [已核：seh-bridge §1.6.2–1.6.3/§1.9.7；context.md] | SEH4 的 AV/FP filter 只有在 cost-fault 产生 code 正确、字段完整的 guest record 时才有意义；否则只能测 cleanup/非硬件分支；E6/E9 依赖 cost-fault 里程碑 [推断] | 与 cost-fault 定义统一 record API；在两端用注入/合成 record 做 filter 测试；macOS 用 signal/Mach 实现在 cost-fault 侧验证 |
| 8 | **栈在 arena 的展开** | macOS arm64：同栈内 17 层 throw/catch + 17 cleanups 通过（30 checks/0 fail）；异常跨手动栈切换 **exit 134**；win64 W1–W12 未跑 [已核：stack-arena §1.3.3–1.3.4；待核 win64] | 若 host 栈在 arena 且没有手动 SP 切换点，EH 展开可工作；若为 alloca/旧机制引入手动切换，异常不能穿过；若最终退回 OS 栈+物化，跨帧 EH 成本/失败面改变 [推断] | 等 stack-arena 的 win64 实验；EH 生成物必须避免在异常传播路径上切 SP；跨 shim/回调也要单独验证 |
| 9 | **跨 shim/回调展开** | 方案要求 host unwinder 穿过 shim/函数边界；旧 AOT 的 `seh_boundary`/sync 帧是旧模型；host C++ 异常的边界合同尚未实现 [推断] | shim 若被编译为 `noexcept`/`extern "C"`/带 `catch(...)`，可能截断或吞掉 guest 异常；跨 host 回调的异常传播需要额外测试/适配；E8/E9 上移 [推断] | 两端设计 shim 异常合同；用 host→guest callback 夹具测正常/异常路径；与函数地址表调用边界一起设计 |
| 10 | **104/146 handler 出口与 574 非立即状态写** | 仅 42/146 有 `mov eax,imm;ret`；其余含 `__EH_epilog3`、jmp 共享 rethrow、新 throw；574 条状态写非立即；6 个 try 函数未匹配立即数 [已核：eh-patterns §1.4.2–1.4.3/§2] | 若出口分类后发现很多特殊形态，E3/E5 需逐类处理；状态写若不能全静态化，需要运行时状态映射/保守支持 [推断] | 全量落 handler 出口表与状态写分类；未支持者显式 abort（不是静默） |
| 11 | **guest EH 运行时函数的替换覆盖** | 374 throw 点（86 hidden）、20 `__catch$`、78 chunk-only handler stub、544 handler stubs、110 pro3、`___DestructExceptionObject`/`CallCatchBlock`/`FindHandler`/`___FrameUnwindToState`/`__BuildCatchObject*` 等都在 guest 代码里；是否还有一些间接/取址调用未发现 [已核/下界] | 若替换不彻底，旧 guest 运行时仍会以 guest 方式执行/走 fs:0，和 host EH 冲突；E1/E3 需全量替换点清单 [推断] | 以 PE 引用+取址+间接调用下界清点；生成期硬错误未覆盖入口；两端运行验证 |
| 12 | **`exception_ptr`/PTD 字段同步** | 启动 `_InitBadAllocException` 无条件；`current_exception`/重抛只在 PPL 错误路径；`__ExceptionPtr` 是 guest 堆对象；PTD `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c`；`_set_se_translator` 在 `+0x80` [已核：rtti-exception §1.4–1.5；tls-lifecycle §1.4.2] | host throw 不自动写 guest PTD；若完整保留 guest `__ExceptionPtr`，需要同步/替换；PPL 错误路径是否首版支持可改变 E7 范围；若需要跨线程 exception_ptr，生命周期/引用计数成本增加 [推断] | 确认首版是否覆盖 PPL 错误路径；设计 guest PTD↔host 异常状态同步点；启动/退出测试 |
| 13 | **RTTI 函数替换 vs 翻译对 SEH4 的影响** | `___RTtypeid`/`___RTDynamicCast` 有 SEH4 frame + AV filter；RTTI 正常路径需要（Live2D）；RTTI slice 负责实现 [已核：seh-bridge §1.9.3–1.9.4；rtti-exception §0/§5] | 若 RTTI 用 host helper 替换，SEH4 AV filter 一起消失（需显式差异）；若翻译 guest RTTI，其 SEH4 帧进入 E6。两条路线改变 E6/E8 成本 [推断] | 与 RTTI slice 统一定实现路线；若保留 guest 函数，评估其 SEH4 帧的映射；若替换，登记 AV 差异 |
| 14 | **AGERC/跨模块** | AGE 动态 `LoadLibraryA("AGERC.DLL")`；AGERC 自身有 EH/`__except_handler4` 代码；跨模块类型名相同可比较（`_strcmp`）；AGERC 研究延后 [已核：eh-patterns §1.6；rtti-exception §1.5] | 跨模块异常传播/同名类型/不同模块 FuncInfo 可能增加 E1/E4/E6（模块边界）和未来预算；当前 544/817 只算 AGE 本模块，不含 AGERC [推断] | 后续 AGERC slice；跨模块测试；不把当前估算外推到 AGERC |
| 15 | **显式 `RaiseException`/`RtlUnwind` 与 translator 交互** | 目标有 `RaiseException` IAT 4 点（含 FP/exception_ptr 重抛路径），guest EH 运行时内部也有 `RtlUnwind`；translator 安装点/复位仅在主线程；worker 无 translator [已核：seh-bridge §1.4/§1.6；tls-lifecycle §1.4] | 这些显式路径由 cost-fault 还是本 slice 接管需定；若 guest FP helper/异常路径仍走 guest `RaiseException`，需与 host EH/SEH4 统一，否则可能出现两套异常源；E6/E7 边界成本 [推断] | 与 cost-fault 的共同接口（§7）；清点所有显式 Raise/RtlUnwind 在替换后的归宿 |
| 16 | **`__except1/2`、SEH4 filter=0 形状的精确语义** | `__except1/2` 是 FP 数学 helper，不是 filter（5/1 个调用点）；filter=0 记录是 `__finally` 形状为 `[推断]`；`0x4F1290` 的 cleanup 调用链路 [已核/推断：seh-bridge §1.9.3–1.9.5] | 若把 `__except1/2` 误算成 filter 会低估/错估；filter=0 的精确语义（正常路径 vs 异常路径）影响 cleanup 映射测试；若某些 "cleanup" 实际上是 filter 或反之，E6 调整 [推断] | 用 guest C 源码/反编译对照或运行样本确认 record 语义；与 FP slice 的 `__except1/2` 分开 |
| 17 | **异常跨 `noexcept`/函数边界与宿主默认行为** | 生成函数需 host EH 开启；shim/回调必须有展开信息；Q 没有 oracle，验收只看已知路径 [口径] | 任何 `noexcept`/`extern "C"`/终止语义会改变可观察结果；测试覆盖不足时问题会静默；E8/E9 [推断] | 统一生成属性；静态检查生成函数 unwind 信息；两端运行探针 |

---

## 7. 与 cost-fault 的接口

> 本报告不实现/不估 cost-fault；这里列出需要共享的边界，避免两 slice 对“谁拥有 record、谁拥有 handler 搜索、谁构造 SE_Exception”出现缺口或重复。

### 7.1 分界原则

- **cost-fault**：硬件 fault 的**捕获与 guest 记录生成**、per-thread translator 的安装/选择/调用时机、`SE_Exception`（828 B）对象中 ER/CONTEXT 的填充、显式 `RaiseException` 的语义、故障点的 guest EA 映射、安全点（signal/VEH 内不直接 throw）、线程/故障上下文。**主循环 `sub_412290` 的 `_set_se_translator(sub_4539B0)`/复位点与 PTD `+0x80`** 的状态归属也在这条线上（或 TLS slice，需与 cost-fault 约定）[已核：seh-bridge §1.3/§1.6；tls-lifecycle §1.4.1]。
- **cost-eh（本 slice）**：把 translator 作为一个普通已翻译 guest 函数调用之后，其 `__CxxThrowException` 重写为 host throw；`catch(SE_Exception)` 的 guest 类型匹配/对象复制/析构/handler 执行；所有 C++ EH 的 throw/catch/cleanup/rethrow；39 个 SEH4 帧的 scope/cleanup/filter 映射（filter 的筛选**代码**）；异常对象生命周期与 SEH4 中 C++ 异常对象的析构钩子归属。
- **共同拥有（必须显式接口）**：SEH4 filter 对 **AV/非法指令/FP/CLR** 的判断（cost-fault 提供 record/码；cost-eh 执行/searched 顺序）、SEH4 handler 与 C++ frame handler/translator 的**搜索顺序**、异常对象析构（SEH4 `0x4F1290` 的 `___DestructExceptionObject` 钩子 vs host 运行时），以及 guest `fs:0` 链在 host 模型中的表示。

### 7.2 需要 cost-fault 提供/共享的

1. **per-thread 的 guest x86 `EXCEPTION_RECORD`（0x50）、`CONTEXT`（0x2CC）与异常信息**：至少 `ExceptionCode`、`ExceptionFlags`、`ExceptionAddress`、`NumberParameters`、`ExceptionInformation[0/1]`、guest `Eip`/`Esp`/`Ebp`/EFLAGS/段寄存器（translator 会读 15 个字段；`catch(SE_Exception)` handler 读 CONTEXT 的 `Eip/Esp/Esi/Ebp` 等）；**两端的字段语义一致，但来源是各自宿主 trap/signal** [已核：seh-bridge §1.1.3–1.1.4/§1.6；推断]。
2. **故障→安全点→异常入口**：不能在宿主 signal/VEH 回调内直接做 C++ throw；需要一个“记录 pending fault/CONTEXT → 在安全点（返回 guest 函数/shim 边界等）进入 host EH”的协议；cost-eh 需要知道这个入口在何处、以什么异常对象进入 [已核：seh-bridge §1.6.1；推断]。
3. **哪些异常码/捕获被支持**：至少 AV `0xC0000005`、非法指令 `0xC000001D`、FP 码 `0xC000008D/8E/8F/90/91/92/93/0xC00002B4/0xC00002B5`、CLR 码 `0xE0434352/0xE0434F4D`、C++ `0xE06D7363` 的边界；SEH4 filter 的表依赖这些码（14 filter 表 [已核：seh-bridge §1.9.4]）。如果 cost-fault 只支持 AV，需明确其余码的偏差。
4. **per-thread translator 状态/调用**：`_set_se_translator` 是 per-thread（PTD `+0x80`，主线程循环安装/复位，worker 初值 NULL）；cost-fault 需要读/调用它，并在故障线程上调用；cost-eh 需要 translator 的 host 函数入口（由翻译器生成）和其 `__CxxThrowException` 被重写后的 throw 接口 [已核：tls-lifecycle §1.4.1；推断]。
5. **显式 `RaiseException` 的 guest SEH 分发**：`RaiseException` IAT 4 点（含 `0x47F8A5` 的 AV、`0x4E8AB0`/`0x50567A`/`0x50C5A9` 的 CRT FP/exception_ptr 重抛路径）；guest C++ `__CxxThrowException` 不经 OS 路径（由 cost-eh 重写）；显式 RaiseException 是否也走 host throw/SEH4/translator 需要与 cost-eh 对齐 [已核：seh-bridge §1.4；推断]。
6. **硬件 record 到 SEH4/C++ frame 的派发顺序**：目标有 39 个 SEH4 帧（部分 filter 直接接 AV/FP）、75 个 C++ try 函数、translator。`__CxxFrameHandler3` 的 foreign 分支会调 translator；SEH4 `0x4F1290` 不调 translator。**必须保持“更内层的 SEH4/C++ frame 先看到 fault”这一搜索顺序**：若 cost-fault 把 AV 直接交给 translator，而离 fault 更近的 `___RTtypeid`/`___set_fpsr_sse2` 等 SEH4 filter 本应接住，就会行为不同 [已核：seh-bridge §1.9.6–1.9.7；推断]。这需要 cost-fault 的 fault 派发器调用 cost-eh 提供的 SEH4 scope/filter 判定表（或共用本 slice 的 SEH4 元数据）。
7. **SEH4 帧的“filter 检查的是哪个 guest EA/函数”**：如 `___RTtypeid` 内的 AV、`___set_fpsr_sse2` 内的 AV/非法指令；cost-fault 需提供 faulting guest EA 与当前 frame 的映射，供 cost-eh 判断哪个 scope record 的 filter 能看到它 [推断]。
8. **CONTEXT 字段的精度**：`catch(SE_Exception)` 的 handler 会格式化/打印 15 个寄存器字段；cost-fault 若只合成最小 CONTEXT，错误文本会不同；这是显式差异，必须由双方登记 [已核：seh-bridge §1.6.1]。
9. **显式 `RaiseException`/`RtlUnwind` 与翻译后 guest EH 运行时**：若 guest 代码里仍有 `RtlUnwind`/`RaiseException` 调用（例如 FP helper、exception_ptr 重抛）被翻译，需要 cost-fault 决定是否作为 OS 原语模拟；本 slice 的 host EH 不应让 guest 再走 fs:0 链 [推断]。

### 7.3 cost-eh 提供给 cost-fault / 双方共享的

- `throw_guest`/host 异常类型、guest 异常对象 handle、类型匹配与 CTA/TypeDescriptor 数据访问；`__CxxThrowException` 的 host 替换语义；rethrow/active exception 状态。
- SEH4 frame 的 scope table/record/filter 判定入口（供 fault 派发器在正确顺序调用）；SEH4 cleanup/finally 执行；`0x4F1290` 的 filter 调用、handler transfer、C++ 异常对象析构钩子。
- `catch(SE_Exception)`/typed catch 的 handler 与对象 copy/dtor（当 translator 抛出的 `SE_Exception` 进入 host EH 后）[推断]。
- 异常/SEH4 的偏差登记与测试夹具：在没有真实 fault 的情况下，用合成 ER/CONTEXT 或注入异常测试 SEH4 filter/cleanup 与 C++ catch；cost-fault 的 fault 捕获测试可复用这些路径 [推断]。

### 7.4 明确的依赖与重叠（不重复计）

| 项 | cost-fault | cost-eh | 说明 |
|---|---|---|---|
| AV/FP/非法指令**检测与 record 生成** | 拥有 | 消费 | 本 slice 的 SEH4 映射/测试以注入/合成 record 为前提；真实 fault 需 cost-fault |
| SEH4 filter **判定/执行/搜索顺序** | 提供 record/码；按协议调用 | 拥有（映射到 host/guest filter code） | 需要共享“更内层 frame 优先”的派发顺序；否则 cost-fault 直接调 translator 会绕过 SEH4 filter [推断] |
| translator 安装/调用/`SE_Exception` 构造 | 拥有 | translator 被当 guest 函数翻译；其 throw 变成 host throw；catch(SE_Exception) 归 EH | 若 cost-fault 自己合成 SE_Exception 而不是调用翻译后的 translator，需改变对象/字段归属 [推断] |
| `0x4F1290` 对 `0xE06D7363` 的 `___DestructExceptionObject` 钩子 | 可能提供 guest EH 对象析构语义的一部分 | 拥有/协调（与 host 异常对象生命周期） | 避免双重析构/漏析构；需要统一 owner [推断] |
| 异常对象 CONTEXT 字段的误差 | 捕获/填充精度 | 在 SE_Exception 对象中复制/持有；catch handler 读取 | 字段缺失时会改变错误文本（显式差异）[已核/推断] |
| 线程/TLS/PTD 基础设施 | translator 的 per-thread 状态/调用 | `+0x88` 等异常字段与 `__ExceptionPtr` 对象 | 需要 TLS slice 提供 per-thread PTD；避免多个 slice 各维护一份 |
| 显式 `RaiseException`/FP helper 异常 | 拥有其 guest SEH 分发 | C++ EH/SEH4 frames 是接收方 | 要决定 FP helper 路径是否也走 host EH 或保留 guest SEH；否则两条异常源 |
| RTTI 函数（`___RTtypeid`/`___RTDynamicCast`） | 提供 AV/record；SEH4 filter 需要 | SEH4 帧的映射；RTTI 实现本身不在本 slice | 若 RTTI 改为 host helper，SEH4 AV filter 语义需显式登记 |

---

## 8. 边界与未做

- **只读约束**：没有改任何 tracked 文件；没有构建产品、没有跑全量 `ctest`/`pnpm test`、没有 commit；没有起子代理。末尾 `git status --porcelain` 与开始一致（仅 `.tmp` 下本报告/既有临时输出，gitignored）。
- **读过**：`.tmp/redesign-verify/context.md`、`summary.md`；`eh-patterns.md`（§0、§1.2–1.6、§2）、`seh-bridge.md`（§1.6–1.9）、`rtti-exception.md`（§1.4–1.7）、`tls-lifecycle.md`（§1.4、§1.6）、`abi-signature.md`（标题/清单范围）、`stack-arena.md`（§1.3.3–1.3.4）、`special-stack-forms.md`（§1.7）、`fp-rounding.md`（标题/清单范围）；`docs/05-redesign/2026-12-17-lift-technical-plan.md`（§1.6–§1.10、§3）；`docs/05-redesign/2026-12-17-lift-plan-audit.md`（§2.1–§2.3、§5）；`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/REPORT.md`（§3–§6）；`apps/emulator-lift/src/core/seh.h` 头注与部分实现位置；`apps/emulator-lift/CMakeLists.txt` 相关段。
- **本次复跑**：`python3 .tmp/redesign-verify/eh-patterns/structure.py`（输出 `cleanup-only 742` 等，和报告一致）；`python3 .tmp/redesign-verify/eh-patterns/ehmeta.py`（样本 `FI 0x54a87c...` 输出，和报告一致）。这两次只读分析脚本的 `.out` 落在既有 `.tmp` 目录，不改 tracked 文件。
- **未做**：
  - 没有做任何针对新 lift 的 EH 原型/构建/双平台代码生成实验；§6 中标 [待核] 的生成物 feasibility 都需后续实验。
  - 没有独立重算全部 EH/SEH4 数字；权威读数引用各 slice 报告（本次只对结构脚本做了抽样复跑）。
  - 没有给 SEH4 的 `0x4F1290` 写等价实现或验证；没有对 104 个 handler 出口做全量分类；没有实现/验证 `__BuildCatchObject` 规则、`exception_ptr` 同步、host/guest 异常对象桥。
  - 没有估算硬件 fault/translator（cost-fault）、基础翻译器、RTTI 实现、ABI 签名、栈机制实验、AGERC、产品验收。
  - 人日估计没有经过团队速度/历史同类任务校准；没有给虚假精确日期。父级若要用作排期，按 §5.3 加缓冲/用上界。
- **报告日期/时区**：2026-12-17（Asia/Shanghai）；工作树 `main` @ `75ba08b7`。

---

## 9. 追加（2026-12-17 13:33+）：Stage 0 —— 只识别并忽略 EH/SEH4、任何 guest 异常/硬件异常 terminate/abort

> 本小节回答用户 2026-12-17 追加问题。上文 §0–§8 的“完整集 50–90 / 最小集 30–55”口径不变；本小节是**另一条前置路线** Stage 0 的边界、成本、与完整集/`cost-fault` 的关系。只读；新增一次性探针在 `.tmp/redesign-verify/cost-eh/stage0_probes.py`。`[已核-本次]` = 本轮新跑/新读到的读数；其余引用仍按前文口径。

### 9.0 结论摘要

- **Stage 0 可以做，但不是“零成本识别并忽略”**。它必须保留/替换若干正常路径依赖；本轮核对到报告已有的一个关键事实：**目标的正常退出本身就是 C++ 异常**（`sub_412290` 在 `GetMessageA` 返回 0 时抛 `Command_Exit_Exception`，同函数 catch）。因此“任何 guest 异常 terminate”会让**正常退出**先中止（§9.2）。
- **Stage 0 增量成本约 16–30 人日**（点估 ~20–22；含干净退出/启动异常对象；不含基础翻译器、不含产品验收）[估]。完整集仍按 50–90 人日准备；Stage 0 不是完整集的“预付款”，后续做完整集时识别/帧工作可复用，但 abort 桩/丢弃策略要返工（§9.4/§9.7）。
- **必须一开始就做**：EH/SEH 结构识别 + **prologue/epilogue/帧 lowering**（707 标准序言 + 110 `__EH_prolog3*` + 107 `__EH_epilog3` + 38 `__SEH_prolog4` + 36 `__SEH_epilog4` + 1 inline）；保留正常 cleanup 与 **SEH4 共享清理代码**；`__CxxThrowException`/硬件 fault 的 terminate 桩；启动 `_InitBadAllocException`/`__ExceptionPtr` 的保留或 stub；正常退出（`Command_Exit_Exception`）的处理决定。
- **可以延后到完整集**：CFG/状态恢复、try 区结构化、host try/catch/landing pad、catch 类型匹配、异常对象 copy/dtor（unwind 用）、rethrow/嵌套/同帧 cleanup+catch、SEH4 filter/scope/handler、`exception_ptr`/PTD、translator。
- **与 cost-fault**：Stage 0 不再需要其最小集 11–19 人日中的 translator/ER/CONTEXT/`SE_Exception`/SEH4 接缝；只需保留约 **2–5 人日**的“安全 terminate”工作（若接受裸信号崩溃则约 0–2），可省约 **7–14 人日**；两端仍需宿主 fault 捕获/终止钩子（除非接受裸崩溃）[估]（§9.6）。

### 9.1 可行性/边界：哪些可以只识别丢弃、哪些必须在正常路径保留

#### 9.1.1 C++ EH 结构

| 结构 | 正常路径依赖？ | Stage 0 处理 | 依据/风险 |
|---|---|---|---|
| 标准 EH 序言（707 个）：`push ebp; mov ebp,esp; push -1; push handler; mov eax,fs:0; push eax; ...; fs:0=node` 中的 **EH 注册部分** | 否（仅异常派发用） | 丢弃 `push -1/push handler/fs:0`、handler 关联、state 初始化；**保留** `push ebp/mov ebp,esp`、`sub esp,frame`、局部布局、保存/恢复寄存器、栈探测 | EH 注册是可识别模式；帧本体不能丢 [推断/已核结构] |
| `__EH_prolog3*`（110 个：95/11/3/1）与 `__EH_epilog3`（107 个 call） | **是**（它们做正常帧分配/恢复、寄存器保存/恢复） | 不能把 call 丢掉：替换为等价正常帧 setup/teardown；只丢弃 fs:0/异常注册/state 初始化 | 原型 §3.6 的 helper 字节；`__EH_epilog3` 全指令流 107 个 call [已核-报告] |
| `[ebp-4]` 状态写（816/817 函数、2853 条） | 直接读=0；只由 guest EH 运行时读 | 可丢弃，或保留为普通内存写（若帧布局仍在）；不能增加正常语义 | 直接读 0；地址泄露/共享内存间接读未完全排除 [已核/待核] |
| `__CxxFrameHandler3`（`0x4E7094`）与其 544 个 handler stub / `FuncInfo` / `TryBlockMap` / `HandlerType` / `UnwindMap` | 否（异常派发用） | 不生成、不调用；Stage 0 不必解析全部元数据（只需识别 prologue/throw/异常块边界） | 正常路径没有调用这些 handler（见下）[已核-本次] |
| catch/cleanup funclet 块（`HandlerType.addressOfHandler` / `UnwindMap.action`） | 正常路径不通过它们做清理 | 可按“异常专用/unreachable”跳过；正常析构调用是**显式**调析构目标，不经过 action 包装 | 对全部 **1609** 个 action/handler 地址扫描整段 `.text`：直接 `E8/E9` 命中 **0**；同函数内 `+0..+15` 近邻命中 **0**；原型 `sub_401100` 的正常路径直接调 `sub_436500`/`sub_454920`，不是 action `0x513410`/`0x51341B` [已核-本次 + 原型] |
| `__CxxThrowException`（`0x4E8A6E`）与其 374 个直接 call（288 visible + 86 hidden；4 个 dual-use rethrow 路径） | 否，**除正常退出**（见 §9.2） | 把 `__CxxThrowException` **函数本体**替换成 host terminate/abort 桩（覆盖隐藏 86 个与间接调用）；不要逐 call 点改 374 处 | 86 hidden/function 背景见前文；函数 stub 覆盖所有 374 个 call；同时把 `RaiseException`/`RtlUnwind` 的 guest 异常链 stub/abort [已核/推断] |
| `__catch$`（20 处） | 否 | 忽略（只在 `.data` handler 操作数） | [已核-报告] |
| 异常对象 copy/dtor（`copyFunction` 55/65、`pmfnUnwind` 26/35、`__BuildCatchObject*`、`___DestructExceptionObject`） | 否（unwind/catch 用）；但**启动期 `__ExceptionPtr` 对象模型**用到 ThrowInfo/CTA/copy/dtor | 作为 unwind 语义忽略；启动期看到 §9.1.2/§9.2 保留或 stub | 启动路径不需要 host EH/unwind，但需要 guest 对象/数据或替换物 [已核-报告] |
| `__ExceptionPtr`/`_InitBadAllocException` 启动对象模型 | **是（无条件启动/退出）** | 保留 guest 对象模型（含 ThrowInfo/CTA、`_CopyException`、`_CallCopyCtor`、atexit）或显式 stub；不能“无操作地忽略” | XCU 表 `0x51D560=0x51C2A9`；退出 `0x51C423`；不读 PTD/`current_exception`，成功路径不抛；失败路径抛 `bad_alloc` [已核：rtti-exception §5.4] |
| `_set_se_translator` 安装/复位（`0x4122CE`/`0x41389C`）、`_set_new_handler`（紧随其后） | **是（主循环入口/退出，正常）** | 保留 guest 函数/PTD 写入，或按原返回值语义 stub；不安装/不使用 translator 桥 | 仅主线程安装；不触发任何 throw；Stage 0 不调用 translator [已核：seh-bridge §1.3；tls-lifecycle §1.4] |
| RTTI 正常调用：`___RTtypeid`/`___RTDynamicCast` | **是（Live2D 正常 draw 路径）** | 保留函数与它们的正常帧/prologue/epilogue；失败抛 `bad_typeid`/`bad_cast` 时 terminate；其 SEH4 AV filter 在 Stage 0 被 terminate 取代 | 正常路径静态可达；失败才抛；SEH4 filter 只接 AV [已核：rtti-exception §0/§1.2/§5] |
| 正常析构/清理（C++ 对象、容器、`__ArrayUnwind`/eh vector iterator） | **是** | 保留显式析构调用与正常 cleanup 指令；不要因为丢弃 EH 元数据而丢这些代码 | 正常代码显式调用析构目标；`__ArrayUnwind`/vector iterator 有正常调用 [已核-本次/报告] |

**小结（C++ EH）**：可丢的是**注册、异常表、异常 handler/catch/cleanup funclet 语义、异常对象 unwind 模型、type matching**；必须留的是**正常帧（尤其 110 pro3 + 107 epilog3 helper）、正常局部/寄存器/栈探测、显式析构、SEH4 共享清理、启动 `__ExceptionPtr` 对象模型、正常 RTTI 与正常退出控制流**。

#### 9.1.2 SEH4 结构

| 结构 | 正常路径依赖？ | Stage 0 处理 | 依据/风险 |
|---|---|---|---|
| `__SEH_prolog4`（38 个 call）/ `__SEH_epilog4`（36 个 call） | **是**（正常帧分配/EBP 建立、寄存器保存/恢复、退出恢复） | **不能丢**；替换为等价正常帧 setup/teardown；只丢弃 `fs:0` 注册、scope table 使用、SEH cookie/state、`0x4F1290` 关联 | helper 字节见下；`_setlocale` 的 `push 0x14` 但函数体使用 `[ebp-0x24]`；`_printf` 的 `push 0xc` 但函数体使用 `[ebp-0x1c]`：**参数不是完整 EBP 负偏移上界**（helper 还压了 EH/状态槽）[已核-本次] |
| `__SEH_epilog4` | **是**（恢复 fs0/寄存器/EBP/RSP） | 保留等价正常 epilogue；去掉 fs0/scope 恢复 | helper 字节 [已核：seh-bridge §1.9.1] |
| inline 帧 `__IsNonwritableInCurrentImage`（`0x505240`） | 否（仅由 `0x4F1290` 在 C++ 异常码路径调用） | 可忽略整段/其 SEH 语义；但若正常代码另有调用须保留其正常代码 | `0x4F1290` 的 `0xE06D7363` 钩子；inline 帧 1 个 [已核：seh-bridge §1.9.2] |
| scope table（39 个）/scope record（47：14 filtered + 33 filter=0）/handler `0x4F1290`/filter | 否（仅异常派发/filter） | scope table/filter 分发/`0x4F1290` 不生成、不调用；`__XcptFilter`、14 个 filter 可忽略 | `0x4F1290` 无直接 call；filter 只在 handler 内 [已核：seh-bridge §1.9] |
| **filter=0 cleanup handler 代码**（33 条记录的 handler） | **是（正常代码会直接调它们）** | **不能整体丢弃 handler 块**；保留正常代码可达的 cleanup 块；只删除 scope/filter 注册与异常派发。正常路径的 `__finally`/清理是**正常指令流里的直接 call**，不是由 `__SEH_epilog4` 自动执行 | 本次扫描：**27/38** 个 prolog 帧函数在自己的函数/ chunk 内有直接 call（共 **33** 个目标），全部落在 **filter=0** record 的 handler 附近（0–9 字节），无任何指向 filtered handler 的 call；其中 `CallCatchBlock`/`___FrameUnwindToState` 本身只在异常路径调用（Stage 0 可整函数跳过），其余多数是正常可达的 CRT/STL 函数；例子 `_setlocale`（call `0x4E9B3B`/`0x4E9B47` → cleanup record handler `0x4E9B32`/`0x4E9B44`）、`_printf`（call `0x4EDC7C` = handler）、`_fflush`（`0x4EDE78`）、`_fclose`（`0x4EE9BE`）、`__onexit`（`0x4E8737`）[已核-本次] |
| `___tmainCRTStartup` 的 SEH4 帧（`0x4EDA78`）包住 `_WinMain` | **是（启动到退出常驻）** | 保留正常 prologue/epilogue/帧；丢弃 fs0/scope/filter；filter `0x4EDBA0`→`__XcptFilter` 的 FP/signal 语义在 Stage 0 变为 terminate | 启动链 `start 0x4EDBDE → ___tmainCRTStartup 0x4EDA71 → _WinMain 0x4EDB86` [已核：seh-bridge §1.9.6] |
| `__except1`/`__except2`（5/1 个调用点） | **是（FP 数学 helper，不是 SEH4 filter）** | 保留为正常 FP 数学代码（它们的 `__raise_exc`/`RaiseException` 失败路径可 terminate）；不要当 scope filter 删 | [已核：seh-bridge §1.9.5] |
| `___set_fpsr_sse2`（SEH4 1 条，正常由 `__setdefaultprecision` 调） | **是（启动设置 FP 控制状态）** | 保留函数/帧/prologue；filter（AV/非法指令）在 Stage 0 terminate | 调用链 `__setdefaultprecision → __controlfp_s → __control87 → ___set_fpsr_sse2`；无业务直接调用 [已核：fp-rounding §1.4] |
| `_setlocale`/`_printf`/`_fflush`/`__setmbcp`/`_fclose`/`__write`/`__commit`/`__close`/`__lseeki64`/`ContextBase::DetachStealers`/`WorkQueue::TryToSteal` 等 | 部分/条件（stdio/locale 业务可达；ConcRT 仅条件） | 若被正常执行，保留正常帧/清理；SEH4 filter/handler 异常语义可丢 | 业务调用点见 seh-bridge §1.9.6；27/38 共享 cleanup [已核] |

**小结（SEH4）**：可丢的是 **scope table、handler `0x4F1290`、filter（含 `__XcptFilter`/14 filter）、fs:0/cookie/SEH state**；**不能丢**的是 `__SEH_prolog4`/`__SEH_epilog4` 的正常帧/寄存器语义，以及 **filter=0 cleanup handler 代码**（27/38 函数正常调用）。

### 9.2 正常路径是否真的不依赖异常

**结论：大部分成立，但有两个明确的反面/例外：**

1. **正常退出就是 C++ 异常（报告已有事实；本次用反汇编复核，关键）** `[已核-本次]`：
   - `sub_412290`（主循环，`_WinMain@16` 在 `0x4BB517 call sub_412290`）里：`0x41237D call PeekMessageA`；`0x412385 jz` 到 `0x4123E5`；`0x412391 call GetMessageA`；`0x412397 test eax,eax; jnz 0x4123C9`（进入消息分发）；**返回 0 时**走 `0x41239B push "Exit\r\n"; call OutputDebugStringA`，随后 `0x4123B8 push __TI1?AVCommand_Exit_Exception@@`、`0x4123C4 call __CxxThrowException@8`。
   - 该 throw 被**同一函数**的 `catch(Command_Exit_Exception)` 捕获：`0x413551`（`// owned by 4122E2`），设置 `[ebp+var_75C]=1`、`[ebp-4]=-1`、`return loc_41389A`；`0x41389A` 复位 `_set_se_translator(0)` / `_set_new_handler(0)`，然后返回/继续。
   - `0x41389A..` 的 catch 入口与 `0x4123C4` 的 throw 在同一 `sub_412290`，这是**关闭窗口/收到 WM_QUIT 时的正常退出**，不是错误路径。⇒ 若 Stage 0 把所有 `__CxxThrowException` 都 terminate，**正常退出会在 `0x4123C4` 处 abort**；若只验证启动/读档而不退出，可能暂时看不到。
   - 可选的顶法：把这一处 `Command_Exit_Exception`（或 `GetMessageA==0` 分支）特判为正常退出/跳到 `0x413551`/直接返回（需验证中间清理）；或给 `sub_412290` 做最小 host C++ try/catch。成本/风险见 §9.4/§9.5。
2. **无条件的异常对象初始化（不是 throw，但必须识别/保留）** `[已核]`：
   - `_InitBadAllocException`（`0x51C2A9` XCU 初始化器 → `0x50CBB1` → `0x50CA1F` `_CopyException` → `0x50C332` `__ExceptionPtr` 构造）**每次正常启动无条件执行**；退出 `0x51C423` 的 atexit 析构 → `__ExceptionPtr::~`/`_DeleteExceptionPtr`。
   - 它不读 PTD `+0x88/+0x8c/+0x90`、不调用 `std::current_exception`/`_CurrentException`；成功路径不抛（失败路径抛 `bad_alloc`，Stage 0 会 terminate）[已核：rtti-exception §1.4/§5.4]。
   - 它仍使用 guest `ThrowInfo`/`CatchableType`、`_CallCopyCtor`、`__ExceptionPtr` 对象模型（guest 堆 `0x54` 字节对象）。所以“异常对象/ThrowInfo/CTA 全部识别丢弃”**不成立**：至少启动/退出这条路径要保留，或显式 stub（并登记 guest 堆/错误路径差异）。

**其他复核（大部分正常路径不 throw/不 fault）**：

- **业务 throw 点**：374 个 `__CxxThrowException` 的静态分布（330 typed / 44 rethrow；业务 typed 246 visible 中大量是 `Command_ShowMessage_Exception`/`BadAlloc_Exception`/`Draw_ReadBMP_Exception` 等）未见“无条件”抛出；除 `Command_Exit_Exception` 的正常退出外，**未找到其他确定的正常主路径 throw** `[推断/未全量]`。但“是否全部在错误路径”没有逐点证明；`Command_ShowMessage_Exception` 本就是消息/错误分支，也可能被用户输入触发 [待核]。
- **STL/`noexcept` 类比不精确**：STL/CRT 的 `bad_alloc`（分配失败）、`length_error`/`out_of_range`/`bad_cast`（`___RTDynamicCast`/`___RTtypeid` 失败时确实 `push __TI2?AVbad_cast/bad_typeid` 并 `__CxxThrowException`）都可能抛出；只要正常成功路径不触发，Stage 0 的 terminate 是“错误路径偏差”，不是“不可能发生” `[已核：rtti-exception §1.1；推断]`。
- **RTTI 正常路径**：`___RTtypeid`/`___RTDynamicCast` 在 Live2D 的 TITLE/ADV draw 路径静态可达；成功路径不抛，失败抛 `bad_typeid`/`bad_cast`；它们的 SEH4 AV filter 仅硬件/非法地址时触发 [已核：rtti-exception §0/§5]。
- **`___set_fpsr_sse2`**：正常由 `__setdefaultprecision` 在启动/控制字 API 调用，不改默认路径的异常；filter 只在 AV/非法指令时触发 [已核：fp-rounding §1.4]。
- **`__IsNonwritableInCurrentImage`/`__XcptFilter`/`___FrameUnwindToState`/`CallCatchBlock`/`___BuildCatchObject*`/`___DestructExceptionObject`**：只在异常/C++ EH 运行时路径调用；Stage 0 可忽略（但不得破坏正常可达的 `__ArrayUnwind`/vector 清理）[已核/推断]。
- **硬件异常**：未发现正常路径故意触发；目标在 BMP/AGF/压缩错误、RTTI 非法对象/AV、FP 错误等错误路径才使用 `catch(SE_Exception)`/SEH4 filter [已核：seh-bridge §1.4/§1.6.4]；正常成功路径应不触发，但未做运行期证伪 `[待核]`。
- **不要求 throw 但需要识别/存根的正常项**：`_set_se_translator`/`_set_new_handler` 安装（主循环入口，`0x4122CE` 后紧接 new_handler）、`_InitBadAllocException`/`__ExceptionPtr` 启动/退出、`___tmainCRTStartup` SEH4 帧、所有正常调用的 SEH4 帧（`_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast`/`_set_fpsr_sse2`/`__ArrayUnwind`/`eh vector iterator` 等）、`_WinMain` 的 C++ fallback `catch(...)` 清理路径（正常 quit 后仍会经过 `sub_412290` 返回，再进入 `_WinMain` 的清理；`_WinMain` 的 catch(...) 只在清理期间抛异常时用）。
- **已知测试路径**：验收用“存档跑已知测试路径”；若路径包含关闭窗口/正常退出，就必然命中 `Command_Exit_Exception`；若只跑到某屏后外部杀进程，可避开。Stage 0 的可行性取决于选择哪类验证路径 [用户需确认，不裁决]。

### 9.3 Stage 0 需要做什么（按实现顺序）

1. **识别/清单（不做 CFG 状态恢复）**
   - 识别 707 个标准 EH 序言（EH 注册段）、110 个 `__EH_prolog3*` call（95/11/3/1）、107 个 `__EH_epilog3` call；
   - 识别 38 个 `__SEH_prolog4`/36 个 `__SEH_epilog4` call + 1 个 inline 帧；39 个 scope table/47 record（14 filtered/33 cleanup）；共享 handler `0x4F1290`；
   - 标记 374 个 `__CxxThrowException` call（含 86 hidden、4 dual-use）与函数本体；标记 `RaiseException`/`RtlUnwind`/handler/filter；标记 `__catch$` 20；
   - 标记 27/38 个 SEH4 函数内“正常路径直接调 cleanup handler”的 33 个 call 目标；标记 `_InitBadAllocException`/`__ExceptionPtr` 启动/退出、`_set_se_translator`/`_set_new_handler` 安装、`Command_Exit_Exception` 正常退出 throw/catch；
   - 输出机器可读清单 + 异常/正常区分类别；无法识别的 prologue/helper 形态在生成期**响亮 abort**（不静默）。
2. **正常帧/prologue lowering（核心工作）**
   - 标准 EH 序言：保留普通帧/EBP/局部/保存寄存器/栈探测；丢弃 EH 注册、handler/FuncInfo 关联、state 初始化、`fs:0` 写入；
   - `__EH_prolog3*`/`__EH_epilog3`：把 helper call 替换/展开成正常帧 setup/teardown（保存/恢复 EBX/ESI/EDI、EBP、栈分配/释放、调用者参数）；丢弃 fs0/异常注册/state；
   - `__SEH_prolog4`/`__SEH_epilog4`：替换为等价正常帧 setup/teardown；**保留完整 EBP 负偏移范围**（例：`_setlocale` 参数 `0x14`、函数体用 `[ebp-0x24]`；`_printf` 参数 `0xc`、函数体用 `[ebp-0x1c]`；helper 还压入 EH/状态槽），保留 EBX/ESI/EDI 保存/恢复；丢弃 fs0/scope/cookie/EH state；不得把 `frame_size` 当全部帧大小；
   - 状态写 `[ebp-4]`：Stage 0 可选择保留为普通内存写（最省分析、需帧槽）或丢弃（需识别 2853 条写并确认无间接读；直接读 0，地址泄露仍 [待核]）；保持 frame 布局时保留最安全；
   - GS cookie：与 EH 分开处理；`__EH_prolog3_GS`/`_GS` 等变体的 guest stack cookie 检查可保留（正常路径能跑）或作为另一个显式偏差丢弃；不要在“丢 EH”时顺手删 GS 检查却登记成 EH 偏差。
3. **异常/硬件触发统一 terminate/abort**
   - 把 `__CxxThrowException`（`0x4E8A6E`）**函数本体**替换为 host 桩：记录 guest 异常类型/对象/TI、当前 guest EA/函数名/线程，按统一策略 `terminate`/`abort`（同时覆盖 374 个 call、86 hidden、间接/dual-use 路径）；不区分 typed/rethrow、不做类型匹配/对象拷贝；
   - `RaiseException`/`RtlUnwind`/`___CxxFrameHandler3`/handler stub/`0x4F1290`/filter/`__XcptFilter` 的 guest 路径：不作为正常运行时调用；若被正常调用则 abort（Stage 0 不做 guest SEH 链/translator）；
   - 硬件 fault：提供最小宿主 fault 捕获（win64 VEH/SEH 或 base 的接入；macOS signal/ucontext），只做“记录 guest/host fault 信息 + 安全终止”，不构造 guest ER/CONTEXT/`SE_Exception`、不调 translator；两端同一退出码/日志格式；
   - `_set_se_translator`/`_set_new_handler`：保留 guest 函数（normal install/reset）或 no-op stub；Stage 0 不维护 per-thread translator 状态，也不调用 translator；
   - 定义 terminate/abort 的可观察合同：日志字段、退出码、两端一致；不静默；
   - **正常退出**：若不实现特殊路径，明确登记“正常退出会在 `0x4123C4` abort”；若要正常退出，则特判 `Command_Exit_Exception`/`GetMessageA==0` 分支（跳 catch/返回或最小 host try/catch），并验证不丢中间清理（`_WinMain` 清理段仍应正常执行）[待核]。
4. **SEH4 正常路径保留**
   - 保留 33 条 filter=0 cleanup 的代码与正常调用（27/38 函数）；只删 scope table/filter/handler 注册与异常派发；不要删除 handler 块；
   - `___tmainCRTStartup` 帧保留正常 prologue/epilogue；filter 丢弃；
   - inline `__IsNonwritableInCurrentImage` 可整段忽略；`__except1/2` 保留为 FP 数学 helper（非 filter）；
   - `_setlocale`/`_printf`/`_fflush`/`___RTtypeid`/`___RTDynamicCast`/`_set_fpsr_sse2` 等正常调用的帧必须可用。
5. **启动 `exception_ptr` 对象模型**
   - 方案 A（保留）：让 `_InitBadAllocException`/`_CopyException`/`__ExceptionPtr`/`_CallCopyCtor`/atexit 作为普通 guest 代码运行；保留 `ThrowInfo`/`CTA`/对象数据；成功路径不得依赖 host EH/`__CxxFrameHandler3`/PTD；失败路径 throw → terminate；退出析构正常；
   - 方案 B（stub）：绕过/替换 XCU 表 `0x51D560` 与 atexit `0x51C423`，让 `m_badAllocExceptionPtr` 不构造；登记 guest 堆/错误路径差异；`std::current_exception`/PTD 本就不在正常路径；
   - 两方案都要在两端验证启动/退出不崩溃；不实现 `std::current_exception`/PPL 错误路径。
6. **测试/文档（两端）**
   - 正常启动 + 已知路径（若含退出，验证 quit 是 abort 还是特判正常）；`_setlocale`/`_printf`/`_fflush` 的 SEH4 正常 cleanup；`___RTtypeid`/`___RTDynamicCast` 正常调用；`__ArrayUnwind`/vector 析构；`_InitBadAllocException`/退出析构；`__CxxThrowException` 注入点 -> terminate；硬件 fault -> terminate；prologue helper 帧/局部布局回归；
   - 文档登记 Stage 0 偏差：所有 guest throw/硬件 fault terminate、错误恢复不复现、SEH4 filter 不复现、`exception_ptr` current/rethrow 不复现、clean quit 的处理方式。

### 9.4 Stage 0 增量成本（单工程师，含实现+自测，不含基础翻译器/产品验收）

> 增量基线仍假设：低层 C++ 生成器、ABI/函数表、guest 内存 helper、host 栈在 arena、RTTI 数据、基本 shim/线程已有；**不含**基础翻译器的工作。Stage 0 比完整集少的是 CFG/状态恢复、host try/catch/类型匹配/对象 unwind 模型、SEH4 filter/scope、exception_ptr/PTD、translator，但多出“识别并丢弃”的专门工作与 prologue/frame 特殊处理。

| 包 | 内容 | 低 [估] | 高 [估] | 依赖 | 主要风险/未知 |
|---|---|---:|---:|---|---|
| **S0-1 识别/清单** | 707 标准 EH 序言、110 pro3/107 epilog3、38/36 SEH4 帧、1 inline、39 scope table/47 record、374 throw（86 hidden）、20 `__catch$`、27/38 共享清理、启动 exception_ptr、`_set_se_translator`/`_set_new_handler`、`Command_Exit_Exception` 清单；正常/异常区标记；生成期 abort 诊断 | 3 | 4 | PE/语料解析；前文分析脚本可参考 | hidden/chunk/共享 chunk；`CxxThrowException` 4 dual-use；哪些 SEH4 handler 正常可达的误判 |
| **S0-2 正常帧/prologue lowering** | 标准序言：去 EH 注册、保留帧/局部/寄存器/探测；`__EH_prolog3*`/`__EH_epilog3` 换成正常帧 setup/teardown；`__SEH_prolog4`/`__SEH_epilog4` 换成正常帧 setup/teardown，保留完整 EBP 负偏移范围；状态写/GS cookie 的丢弃或保留 | 5 | 8 | 基础翻译器的函数 prologue/局部/栈 lowering | helper 总栈效应（参数≠全帧）；EBP/ESP 重排；110+107+38+36 个 helper call；base 若未做通用帧 lowering，另 +5–10 |
| **S0-3 throw/硬件 terminate 桩** | `__CxxThrowException` 函数体替换为 abort；`RaiseException`/`RtlUnwind`/`0x4F1290`/handler/filter 不被正常调用；最小宿主 fault 捕获（两端）+ 日志/退出码；不构造 guest ER/CONTEXT/SE_Exception；`_set_se_translator`/new_handler 安装保留或 no-op | 2 | 4 | 基础翻译器运行期/故障捕获；两端宿主 | 两端 fault 捕获/安全 terminate；裸崩溃 vs 诊断退出；`_set_se_translator` 返回值/PTD 写入；`RaiseException` 4 点背景 |
| **S0-4 SEH4 正常清理/帧验证** | 保留 33 条 filter=0 cleanup 与 27/38 正常调用；只删 scope/filter/handler 注册；`___tmainCRTStartup` 帧；inline 帧忽略；`__except1/2` 保留为 FP helper；两平台正常路径回归 | 2 | 3 | S0-1/S0-2；SEH4 元数据清单 | 误删正常可达 cleanup；只做 prologue 不保留 handler 块；11 个无内部 call 函数需逐一看正常清理形态 |
| **S0-5 启动 exception_ptr** | A：保留 guest `_InitBadAllocException`/`_CopyException`/`__ExceptionPtr`/`_CallCopyCtor`/atexit 正常路径；B：stub XCU/atexit；验证无 EH runtime/PTD 依赖；失败路径 terminate | 1 | 2 | S0-2、guest 对象数据；RTTI/exception_ptr 报告 | 需要保留 ThrowInfo/CTA/guest 对象模型；stub 改变 guest 堆/错误路径；启动成功路径是否真的不用 EH runtime [待核] |
| **S0-6 正常退出特殊处理（可选）** | 特判 `Command_Exit_Exception`（`0x4123C4`）/`GetMessageA==0` 分支为正常退出（跳 catch/返回）或给 `sub_412290` 最小 host try/catch；验证中间清理/`_WinMain` 清理段 | 0 | 3 | S0-1/S0-2；CFG/状态清理（若要最小 try/catch） | 直接跳 catch 可能跳过局部清理；做最小 try/catch 开始接近完整 E2/E3（但只剩这一个函数）；若不接受 abort 退出则必须做 |
| **S0-7 测试/探针/文档** | 两平台正常启动/已知路径；SEH4 正常 cleanup、RTTI/stdio/locale、`_InitBadAllocException`/退出；注入 throw/fault 的 terminate；prologue/frame 回归；偏差登记 | 2 | 4 | 上述各包；不另设 oracle | 无 oracle；已知路径需覆盖退出；错误路径不会在正常测试触发（会掩盖偏差）；两端运行成本 |
| **S0-8 平台/构建集成** | 两端编译生成代码（Stage 0 可不生成 host try/catch/landing pad）；异常关闭/隔离；shim/回调不吞 guest 异常（因为直接 terminate）；运行日志 | 1 | 2 | 基础 ABI/栈/构建；宿主编译器 | 生成代码不需要 EH 表，但 base 生成器/宿主库可能用 C++ 异常，需隔离；两端差异 |
| **合计** |  | **16** | **30** |  | **点估 ~20–22；置信度中低** |

- **不含 §9.6 的 cost-fault 最小集工作**（除 S0-3 的最小 fault 终止）；若 S0-3 依赖 base translator 已有 `guestFault`/host trap，可取下界；若 base 没有故障终止能力，两端需另加约 1–3 人日（可能已由 base 提供）。
- **上表含 S0-6（clean quit）与 S0-5（保留启动 exception_ptr）**；若接受“退出即 abort”、并把启动 exception_ptr stub 掉，可再省约 **2–5 人日**（低–中置信度）[估]。
- **若 base translator 没有通用的 guest frame/prologue 映射**（Stage 0 不能借用其正常帧 lowering），S0-2 需另加约 **5–10 人日**；这属于基础翻译器缺口，不是 Stage 0 估算内。
- **与完整集对比**：完整集 50–90 人日；Stage 0 约 **16–30**（点 ~20–22），约为完整集的 1/3–1/2 量级。Stage 0 **不是完整集的子集**：它包含“丢弃/abort 策略”与 prologue/frame 特殊处理，少掉 CFG/host EH/匹配/SEH4 filter/exception_ptr。若后续做完整集，识别/清单/正常帧 lowering/SEH4 共享清理分析可复用（粗估 8–15 人日工作量），但 `__CxxThrowException`→abort 桩、丢弃 EH 注册/异常块、忽略 handler/filter 的策略要改/返工；**完整集预算仍按 50–90 量级准备，不能把 Stage 0 的 16–30 直接减去** [估]。
- **后续完整集仍需约 40–80 人日（粗估）** [估]：不要把 Stage 0 当成完整集的预付款；它主要价值是提前跑通正常路径和缩小未知（尤其是 prologue/frame 与正常 cleanup 的边界）。

### 9.5 风险/会改变估算的因素

| # | 因素 | 事实/读数 | 对 Stage 0 的影响 |
|---|---|---|---|
| 1 | **正常退出使用 C++ 异常** | `GetMessageA==0` → `0x4123C4 __CxxThrowException(Command_Exit_Exception)`；`0x413551` 同函数 catch（owned by `0x4122E2`）；`_WinMain` 的 try 在其后 | 若 Stage 0 所有 throw abort，正常退出中止；若要求干净退出，必须 S0-6（+0–3）；否则要写清“退出时 abort”偏差 |
| 2 | **SEH4 cleanup 与正常代码共享** | 27/38 prolog 帧函数内 33 个调用点直接调 filter=0 cleanup handler（0–9 字节偏差）；无调用指向 filtered handler；正常 `__finally` 由正常代码直接调，不是 `__SEH_epilog4` 自动跑；其中 `CallCatchBlock`/`___FrameUnwindToState` 是异常专用函数，可整函数跳过 | 不能“只识别并丢弃 handler/cleanup”；保留共享 cleanup 代码是必须；误删会导致 `_setlocale`/`_printf`/`_fflush`/`__onexit`/`__flsall` 等正常清理丢失 |
| 3 | **SEH4 prologue 兼任帧分配** | helper 设置 EBP/save regs；`_setlocale` 参数 `0x14` 但函数体用 `[ebp-0x24]`；`_printf` 参数 `0xc` 但用 `[ebp-0x1c]`；helper 还有 EH/cookie/state 槽 | 不能删 `__SEH_prolog4`/`__SEH_epilog4` call；需精确复制总帧/局部布局；base translator 若不做通用帧 lowering，成本上移 |
| 4 | **C++ handler/action 是否正常调用** | 对 1609 个 action/handler 地址，`.text` 直接 E8/E9 命中 0；同函数 +0..+15 近邻 0；正常析构直接调 destructor 目标 | 可把 C++ unwind/catch funclet 视为异常专用（但保持正常显式析构）；若发现间接/取址正常调用，需回退分析 |
| 5 | **启动 `_InitBadAllocException`/`__ExceptionPtr`** | 无条件 XCU/atexit；成功不抛、不读 PTD/current_exception；使用 ThrowInfo/CTA/`_CallCopyCtor`/guest 对象/析构 | 不能静默忽略；保留需 guest 对象模型/数据，或 stub 并登记堆/错误路径差异；若启动成功路径实际调用 EH runtime（未发现）则成本上移 [待核] |
| 6 | **正常 RTTI/stdio/locale 的 SEH4 帧** | `___RTtypeid`/`___RTDynamicCast` 在正常 Live2D 路径；`_setlocale`/`_printf`/`_fflush` 业务可达；`_set_fpsr_sse2` 启动设置；这些函数均带 SEH4 帧 | 正常帧/prologue/清理必须可用；filter/AV/FP 语义在 Stage 0 变为 terminate；正常路径若因 RTTI/FP/内存错误触发 filter，将 abort |
| 7 | **`noexcept` 类比与错误路径** | 目标正常退出就抛 `Command_Exit_Exception`；业务 typed throw 含 `Command_ShowMessage`/`BadAlloc`/`Draw_ReadBMP` 等；RTTI 失败抛 `bad_typeid`/`bad_cast`；STL 可能抛 `bad_alloc` | Stage 0 的错误路径语义与目标不同（错误恢复/消息消失）；“STL 异常不应发生”只是正常成功路径的期望，不是语言/运行时保证；不要据此认为无风险 |
| 8 | **`__CxxThrowException` 隐藏/双用途覆盖** | 374 call（86 hidden；4 jmp dual-use）；函数本体 `0x4E8A6E` | 函数本体替换可覆盖隐藏/间接；若改为逐 call 替换，漏 hidden/dual-use 风险高；泛化到 `RaiseException`/FP helper 要单独处理 |
| 9 | **`__SEH_prolog4` inline/无 epilog 函数** | 38 prolog；36 epilog；`__callthreadstartex`/`_inconsistency` 无正常返回 epilog；1 inline `__IsNonwritableInCurrentImage` 仅异常路径 | 无 epilog 的 2 个函数是 noreturn 路径，需确认 Stage 0 不生成回退；inline 帧可忽略；异常-only 的 prolog 若被误当正常帧会多余工作 |
| 10 | **GS cookie/state 丢弃的语义** | `[ebp-4]` 状态直接读 0；GS `sub_4E73EB` 1,144 个正常 epilogue 检查；`__SEH_prolog4`/`__EH_prolog3_GS` 有 cookie | 丢 GS 检查是独立安全偏差（非 EH）；保留 GS 需要 cookie 全局/检查 helper；丢 state 写入若无间接读成立，但地址泄露未证明；Stage 0 可“保留帧/写”来降低风险 |
| 11 | **`__except1/2` 不是 SEH4 filter** | 5/1 个调用在 `_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`，是 FP 数学错误 helper | 必须保留为正常 FP 代码，不能当 filter/SEH4 丢弃；它们的 `RaiseException`/FP 错误在 Stage 0 可 terminate |
| 12 | **host fault 捕获/两端** | old AOT `guestFault` 是 `_Exit(3)`；新 lift 尚无；win64 VEH/SEH 与 macOS signal/Mach 均需实现；栈在 arena 的异常/回调另见前文 | Stage 0 至少需安全 terminate（两端）；若只裸崩溃，省成本但无诊断；若 base 不提供，S0-3 取上界；不要假定 Windows 宿主能力等于 guest 语义 |
| 13 | **`_set_se_translator`/`_set_new_handler` 正常安装** | 主循环入口 `0x4122CE` 后接 `_set_new_handler`；退出复位；worker 无 translator；PTD `+0x80` | 正常路径会执行安装；Stage 0 可保留 guest 函数/PTD 或 stub，但不能让安装变成异常；不需要 per-thread translator/桥（§9.6） |
| 14 | **异常/C++ EH handler stub 与 `exception_ptr` 运行期调用** | `___CxxFrameHandler3` 544 stub；`__CxxFrameHandler3` 不作为正常调用；`std::current_exception` 仅 PPL 错误路径（本安装全 MPG 正常路径不进入）；启动 initializer 不读 PTD | Stage 0 不需要它们；若正常路径意外触发 hidden throw，会 terminate；PPL/WMV/MP4 路径不在 Stage 0 覆盖（条件路径） |
| 15 | **Stage 0 的“正常路径”未用运行期证伪** | 本报告只做静态读数；用户验收用存档已知路径，不做 oracle | 如果已知路径出现 `Command_Exit` 之外 throw 或硬件 fault，Stage 0 会 abort；需要先跑/观察已知路径（至少要覆盖退出），否则成本/可行性仍是静态判断 |

### 9.6 与 cost-fault 的关系（以及 11–19 人日最小集能省多少）

`cost-fault-bridge.md` 已有最小集 M **11–19 人日**（中位 ~15），组成见其 §3：P1 故障捕获/映射 3–5、P2 ER/CONTEXT/`SE_Exception`/translator 4–6、P3 per-thread 状态 1–2、P5 `RaiseException`/FP/GS 1–2、P6 平台集成 0–1、P7 测试 2–3。Stage 0 若所有硬件 fault 都 terminate：

| cost-fault M 包 | 原 M [估] | Stage 0 仍需？ | Stage 0 保留 [估] | 说明 |
|---|---:|---|---:|---|
| P1 故障捕获与故障点映射 | 3–5 | **部分** | 1–3（或 0–2） | 只需宿主 fault 捕获 + 安全 terminate/诊断；不需要 guest EA→CONTEXT/ER、安全转移后可恢复、显式访存检查的完整语义 |
| P2 ER/CONTEXT/`SE_Exception`/translator 调用 | 4–6 | **否** | 0 | 不构造 guest x86 ER/CONTEXT/828 B 对象、不调 `_CallSETranslator`/不匹配 `catch(SE_Exception)`；`SE_Exception` 对象/catch 路径在 Stage 0 不被执行 |
| P3 per-thread translator/异常状态 | 1–2 | **否** | 0 | 不维护 PTD `+0x88/+0x90`/translator 状态；`_set_se_translator` 的 guest 安装可作为普通 guest 代码保留/无操作；PTD `+0x80` 不驱动任何桥 |
| P5 `RaiseException`/FP/GS 源 | 1–2 | **部分/桩** | 0–1 | 显式 `RaiseException` 的 4 个调用点/IAT 可 stub 成 terminate；不实现 FP 码→`SE_Exception`、GS/UEF 细节；`__except1/2` 保持正常 FP helper（错误时 terminate） |
| P6 平台集成/arena 栈/回调 | 0–1 | 部分 | 0–1 | 只需两端 fault 终止钩子；不需要异常跨回调/跨手动切换的可恢复语义（Stage 0 不允许恢复） |
| P7 测试/探针/文档 | 2–3 | 部分 | 1–2 | 只需 fault/throw->terminate 与正常路径回归；不需要 ER/CONTEXT/translator/catch(SE_Exception) 测试 |
| **合计** | **11–19** |  | **2–5** | 可省 **约 7–14 人日**；若接受裸信号崩溃且 base translator 已有 fault 终止，可更低（0–2）[估] |

- **仍需宿主 fault 捕获（至少安全 terminate）**：如果不做任何捕获，guest 非法访问会由宿主 SIGSEGV/SIGBUS 或 VEH 直接杀掉进程；这算“abort”，但没有统一日志/退出码，也不能区分宿主 bug/guest fault。若 Stage 0 只做早期验证、接受裸崩溃，可省 P1/S0-3 大部分；若要求两端一致诊断/退出码，则至少保留 ~2–5 人日。**两端都要做**（win64 VEH/SEH 或 base 接入；macOS signal/ucontext），不能一端做另一端假定相同。
- **明确不需要的**：`cost-fault` 的 M 中 P2（translator/CONTEXT/`SE_Exception`）、P3（per-thread translator）、SEH4 接缝（其 P4，M 里本来 0）、`catch(SE_Exception)` 的正向恢复/重抛；`cost-fault` 的 P0（3–6 人日安全转移/SEH4/translator 顺序试验）也基本不需要（至多 0–1 做“fault→terminate”冒烟）。
- **Stage 0 与 `cost-fault` 的接口**：只需共享“guest fault/宿主 fault 的识别与终止日志”最小接口；若后续升级到完整集，Stage 0 的 fault 捕获脚手架可作为起点，但 P2/P3 的 translator/ER/CONTEXT/SE_Exception 仍需重新做，不能因 Stage 0 的 terminate 就认为 cost-fault 的 F/M 已完成。
- 显式 `RaiseException`（4 个 IAT 调用点）在 Stage 0 应直接 terminate 而不是进入 translator；guest `_CxxThrowException` 由本 slice 的 throw 桩覆盖，不再走 `RaiseException` 路径。`catch(SE_Exception)` 的三个业务函数（`0x412290`/`0x429460`/`0x43E9F0`）的恢复/重抛语义在 Stage 0 不可达 [已核：seh-bridge §1.6.4]。

### 9.7 结论：Stage 0 能否独立先做？哪些不能只识别忽略？

**能，作为独立的早期验证阶段**，前提/边界如下：

1. **可行性**：Stage 0 可以只保留正常路径所需的帧/prologue、正常析构/清理、启动 `__ExceptionPtr` 对象模型，把所有 C++ throw、SEH4 filter/handler、硬件 fault 统一 terminate/abort；不需要 CFG/状态恢复、host try/catch/类型匹配、SEH4 scope/filter、`exception_ptr`/PTD、translator。**但它不是“只识别元数据即可”**：必须实现 prologue/frame lowering、保留 SEH4 共享 cleanup、处理启动对象模型、决定正常退出。
2. **不能“只识别忽略”、必须一开始做的**：
   - 707 标准 EH 序言的正常帧保留/注册丢弃；110 `__EH_prolog3*`/107 `__EH_epilog3` 的帧 setup/teardown；
   - 38 `__SEH_prolog4`/36 `__SEH_epilog4` 的帧 setup/teardown（含 inline 异常-only 帧判定）；
   - 27/38 SEH4 函数内直接调用的 33 个 cleanup 代码（其中多数正常可达；`CallCatchBlock`/`___FrameUnwindToState` 为异常专用可跳过）——正常可达的部分不能删；
   - 正常 C++ 析构显式调用、`__ArrayUnwind`/vector 清理、正常 RTTI/stdio/locale 的 SEH4 帧；
   - `_InitBadAllocException`/`__ExceptionPtr` 启动/退出（保留或 stub，不能静默丢）；
   - `__CxxThrowException`/`RaiseException`/硬件 fault 的 terminate 桩；
   - 正常退出 `Command_Exit_Exception` 的处理决定（否则退出会 abort）。
3. **可以延后到完整集**：CFG/状态恢复、try 区结构化、host C++ try/catch/landing pad、catch 类型匹配、异常对象 copy/dtor（unwind）、rethrow/嵌套/同帧、SEH4 filter/scope/handler 语义、`exception_ptr`/PTD、cost-fault translator、CRT 替换、AGERC。若 Stage 0 发现正常路径有额外 throw/fault，必须先回到方案/风险表，而不是把它当“应该不会发生”。
4. **风险/判断**：
   - 已知正常退出用 throw → Stage 0 若不做 S0-6 会**在退出时 abort**；若验收路径只跑启动/读档不退出，可能被掩盖；这是最需要用户确认的边界。
   - 错误路径（BMP/AGF/压缩、分配失败、RTTI 失败、SEH4 AV/FP）全部终止；与目标错误恢复/消息显示不同，且 `Command_ShowMessage_Exception` 等可能由用户操作触发 [待核]。
   - `noexcept` 类比不成立为严格性质：目标用异常做正常退出，且 STL/自定义异常在错误路径真实存在；Stage 0 是“正常成功路径 + 已知路径”的验证手段，不是完整语义。
   - Stage 0 成本约 16–30 人日；完整集仍 50–90；Stage 0 不能替代/抵扣完整集的大头（CFG、映射、匹配、SEH4、exception_ptr）；若后续升级，识别/帧/清理分析可复用，但 abort/丢弃策略需返工。

**一句话**：Stage 0 可以作为独立早期阶段，但应把“识别并忽略”改成“**识别、保留正常帧/正常清理/启动对象模型，其余异常语义统一 terminate**”；在实现前必须先确认 **正常退出 `Command_Exit_Exception`** 的处理方式，否则正常退出会被 terminate。

#### 9.7.1 复跑命令（本次新增/引用）

```text
# 正常退出 Command_Exit_Exception
node tools/disasm.mjs --at --ea 0x412350 --lines 35   # GetMessageA==0 -> OutputString "Exit\r\n" -> throw
node tools/disasm.mjs --at --ea 0x413530 --lines 40   # catch(Command_Exit_Exception) @0x413551 owned by 4122E2
node tools/disasm.mjs --at --ea 0x4BB500 --lines 40   # _WinMain: call sub_412290 @0x4BB517; try @0x4BB51C

# SEH4 正常路径 direct call to own handler/cleanup; C++ EH direct call to action/handler
python3 .tmp/redesign-verify/cost-eh/stage0_probes.py
# 读数：
# SEH4: internal direct calls to own code: functions=27 targets=33 cleanup=33 filtered=0
# C++ EH: distinct action/handler addresses=1609; direct E8/E9 exact hits in .text=0; within +0..+15 hits=9; same-function near hits=0
# __SEH_prolog4 0x4F1230: push 0x4F1290 / push fs:[0] / mov eax,[esp+0x10] / mov [esp+0x10],ebp /
#   lea ebp,[esp+0x10] / sub esp,eax / push ebx/esi/edi / cookie / fs:[0]=[ebp-0x10] / ret

# SEH4 prologue frame examples (collapsed; PE byte disassembly)
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4E9A09 0x60   # _setlocale: push 0x14 + body uses [ebp-0x24]
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4EDBE8 0x40   # _printf: push 0xc + body uses [ebp-0x1c]
```

#### 9.7.2 追加小节边界

- 本小节只新增分析/估计；修改仅限 `.tmp/redesign-verify/cost-eh.md` 与 `.tmp/redesign-verify/cost-eh/stage0_probes.py`（gitignored）；未改 tracked 文件，未构建/跑全量测试/commit，未起子代理。
- `git status --porcelain` 收口为空（本轮开始时也为空）。
