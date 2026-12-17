# special-stack-forms — 核实报告（2026-12-17）

> 日期：2026-12-17（Asia/Shanghai）。只读核实；工作树 `/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，main）。
> 目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
> （本机 `shasum -a 256` = `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`，与 context 一致；PE32 x86）。
> 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`，仅作定位；折叠区间按 **EA 从 PE 字节重解码**（capstone 5.0.9）。
> 平台口径：**win x64 与 macOS arm64 同等重要**（用户 2026-12-17 更正）；下文把「guest x86/MSVC 形态」与「宿主侧选择」分开列，不把 win 当主平台。
> 标签：`[已核]` = 本次独立读到/机械验证；`[推断]` = 由已核事实推出但未直接观测；`[待核]` = 没核到/需运行期或别平台。
> 一次性脚本与输出在 `.tmp/redesign-verify/special-stack-forms/`（不入库）；报告只写本文件。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| `__alloca_probe_16` 29 点 / 10 个固定 `__alloca_probe` | **审计的 39 点/22 函数只是 `.lst` 展开下界，不是全量。** 按 `.lst` 展开 + collapsed 重解码 + 全 `.text` 原始字节 `E8` 复核 = **49 个直接调用点 / 31 个函数**：38 个动态 `__alloca_probe_16`（29 展开 + 9 collapsed）+ 11 个固定 `__alloca_probe`（10 展开 + 1 collapsed：`__write_nolock`）。`__alloca_probe_8` 0 调用点；2 条 `jmp` 是 probe wrapper 内部的尾跳，不是调用点。所有 38 个 `_16` 站点的 EAX 都是**运行时计算值**（非立即数）；11 个 `__alloca_probe` 的 EAX 都是立即数（固定帧探测）。 | `scan.py`/`alloca_detail.py`；`raw E8` 全 `.text` 扫到 49 且与已知集合差集为 0；EA 清单见 §1.1；`node tools/disasm-fn summary` 报 3,813 函数/1,805 折叠块/175,141 字节 |
| 动态 alloca 的函数是否正常路径可达 | 13 个业务动态 alloca 函数全部落在 **Ogg/Vorbis 音频解码簇**（`OggStream`/`OggVorbis` 系）：`sub_4D9AC0`/`sub_4DA000` 经 OggStream 方法链进入；`sub_4E2130`/`sub_4E2A30` 在函数指针表 `0x55908C`（经 `off_5530F4` 使用）；`sub_4DB810`/`sub_4DBAE0`/`sub_4DC7D0`/`sub_4DC9C0`/`sub_4DD1B0`/`sub_4DD310`/`sub_4E0DC0`/`sub_4E16D0`/`sub_4E3EE0` 是其调用簇。`_WinMain@16` 的**纯直接调用边**没有到达这些动态站点；静态经 vtable/函数指针表/音频线程有路径，**运行期是否触发 [待核]**。另有 9 个 collapsed 动态站点（8 个函数）在 CRT/Concurrency（locale/写入/ConcRT），不是主渲染路径（[推断]）。固定帧探测函数中，`sub_401100`/`sub_454A20`/`sub_499290`/`sub_4B06D0` 有从 `_WinMain@16` 的纯直接调用路径（[已核] 静态）。 | `node tools/disasm-fn.mjs impact --up 0x4D9AC0/0x4DA000/0x4E2130/0x4E2A30/...`；`graph.py` 直接边 BFS（755 函数）；OggStream vtable/函数表见 §1.1；文档 `audio-feasibility.md` E11（AOGG→OggStream）只作语义旁证 |
| `fuzzy-sp` 2 函数形态 / 是什么 / 可达性 | `.lst` 标 `Attributes: fuzzy-sp` 的确实只有 2 个（`sub_479A80`/`sub_4B0360`），**但 collapsed 里另有 3 个同型**：`__except1`(0x505AF0)、`__except2`(0x505BBA)、`__87except`(0x506F87)，一起是 **5 个 fuzzy-sp-like**。2 个业务函数不是 CRT、不是 setjmp/context save：是 MSVC 16 字节栈对齐序言（`and esp,-16`，保存 incoming EBP，把 retaddr 抄到 `[ebp+4]` 标准槽），函数体内**不读**该副本；无 `fs:0`/EH；两者都用 EBX 访问栈参数，`sub_4B0360` 还取栈参数地址（`lea [ebx+8]` ×3）。两者都可从 `_WinMain@16` 直接调用可达；分别属 3D mesh container 渲染（`sub_479A80`）和 Live2D 模型发射（`sub_4B0360`）。 | `.lst` 序言/尾声；`mov ebp,[ebx+4]` EAs；区间内无 `[ebp+4]` 读取；`disasm-fn impact --up` 到 `_WinMain@16`；`docs/03-emulator/residual-api/3d-gap.md`、`docs/02-engine/spec-audit-2026-10.md` 旁证；§1.2 |
| 显式 ESP/EBP（除标准序言/尾声/帧寻址） | 展开 + collapsed 合计：`and esp,imm` **14**（2 业务 fuzzy-sp + 3 CRT fuzzy-like + 9 CRT 对齐）；`mov esp, <非ebp>` **21**（2 业务 fuzzy 尾声 + 16 `mov esp,[mem]` EH/CRT + 3 `mov esp,ebx` CRT 异常 helper）；`push esp`/`pop esp` **0**；`xchg esp,eax` **1**（`__alloca_probe` 内）；`xchg [esp],eax` **1**；`mov ebp, <非esp>` **19**（2 fuzzy + 17 EH/CRT）；`leave` **383**；`mov ebp,esp` **3,614**；`pop ebp` **4,710**；`pushad/popad` **0**。`__RTC_*`：**AGE 0 处**，AGERC 有。无 `__chkstk` 符号：`__alloca_probe`/`_16`/`_8` 实现探测。审计的 "`and esp` 2 处、`mov esp,[mem]` 0" 是只读 `.lst` 展开；collapsed 重解码反证。 | §1.3 表；`esp_report.py`；`.lst` 与 collapsed 解码；`grep` 计数 |
| GS cookie 形态 | `.lst` 展开计数与审计对齐：`xor reg,ebp` **1,520**；`call sub_4E73EB` **1,144**（审计写 1,145，差 1；本机 `grep`/解码 1,144）；`dword_559A68` **954 行 = 953 条指令 + 1 条数据定义**。加入 collapsed 后：`xor *,ebp` 1,602（含 1 条非 cookie 的 `xor ebp,ebp`），`call sub_4E73EB` 1,273（+129），cookie 全局引用 1,009 条指令（+56 collapsed，其中 `___security_init_cookie` 写、`Security::InitializeCookie`/`SEH_505240` 读、2 条 `xor eax,esp` 在 `__local_unwind2/4`）。业务 cookie 模式为 `[frame-4] = cookie ^ EBP`，只在函数内自洽比较；没有发现它作为语义值传出。新方案可丢弃、或用稳定 frame handle 替换 EBP、或显式保留 guest EBP（与“无 guest ESP/EBP”冲突）。 | §1.4；`cookie_count.py`；`sub_4E73EB` 体（`cmp ecx,ds:dword_559A68; jnz ___report_gsfailure; rep retn`）；1,003 条 cookie 读中 994 条后随 `xor eax,ebp` |
| `setjmp`/`longjmp` | **AGE 未发现**：`.lst`/`.c` 里 `setjmp` 0 行；`longjmp` 仅 1 行 = collapsed 定义 `_seh_longjmp_unwind4(x)`（0x506016），无 `call`/`jmp`/`offset` 引用；无 `__CxxLongjmpUnwind`；无导入。**AGERC**：`setjmp` 0；`longjmp`（大小写不敏感）4 行 = 2 个 CRT thunk（`___CxxLongjmpUnwind@4` 0x10032C76、`__seh_longjmp_unwind4@4` 0x10033103）+ 2 个 collapsed 定义（0x100473A0、0x1007B7D6）；无 `setjmp`。下界：未做全语料间接目标枚举；但目前无符号/导入/取址证据。 | §1.5；`grep -in 'setjmp\|longjmp'` 两语料（AGE 1、AGERC 4）；`.lst`/`.c` 计数 |
| 现有 AOT 实现/文档对照 | 现有 AOT **没有** guest alloca 专用 lowering：`apps/emulator-lift/src/gen/lift_struct.h:13-16` 明确把 `and esp,imm`、`mov esp,<非帧reg>`、`xchg` 碰 ESP 等判为非结构化，并点名 `__alloca_probe` 家族被挡下（旧机制：guest ESP/EBP 状态 + 非结构化/派发/Trampoline）。GS cookie 在旧 AOT 是**guest 自己算**、靠 `[ebp-4]`/guest EBP 保留（`p2-204/key.md`、`thread-model-feasibility.md`），没有专门映射；新方案删 guest EBP 后是新问题。`docs/03-emulator/aot-alloca-evaluation.md` 是 **LLVM `alloca` 做寄存器提升**的评估，不是 guest alloca，**不要引用为已有支持**。 | `lift_struct.h:13-16`；`aot-s7-evaluation.md` §1；`p2-204/key.md:100,115-116`；`thread-model-feasibility.md:396`；§1.6 |
| 宿主侧（win x64 / macOS arm64） | guest 形态是 x86 MSVC；宿主侧选择是：**动态 alloca 如何 lower**、**frame handle**、**是否保留 guest cookie 检查**、**宿主栈/探测/异常展开**。两端都支持动态栈分配；本机 **Apple Clang 17** 对 `arm64-apple-darwin` 和 `x86_64-pc-windows-msvc` 都给 `__builtin_alloca`/大帧发 probe 调用（`___chkstk_darwin` / `__chkstk`）；因此不能假设“只有 Windows 有 stack probe”。两端都必须做“host 栈在 4G arena”实验（Windows TEB StackBase/Limit 与 guard；macOS 无 TEB，Mach 线程栈/guard）。本机默认 Apple Clang 还会插入 `___stack_chk_guard`（宿主 stack protector，独立于 guest cookie）。 | §1.7；`clang++ -O2 -fno-stack-protector -S -target ...` 实测；[待核] 真 MSVC 与两端运行期 |

## 1. 逐项核实

### 1.1 `__alloca_probe_16` / `__alloca_probe`（动态 alloca 与固定栈探测）

#### 1.1.1 口径与计数

- `.lst` 展开里有 `39` 条 `call __alloca_probe*`（10 条 `__alloca_probe` + 29 条 `__alloca_probe_16`），对应审计的 22 个函数（`sub_4DA000` 同时含两种，故 10+29 去重 = 22）。
- **collapsed 重解码**（`.lst` 里没有指令行的 1,805 个折叠块，共 175,141 字节，按 EA 从 PE 解码）新增 10 个**直接调用点**：
  - 9 个 `call __alloca_probe_16`：`0x4EA032`、`0x4EAB69`、`0x4EF17D`、`0x4F99F3`、`0x4F9F04`、`0x4F9FBE`、`0x508477`、`0x508605`、`0x50C579`（owner 见下表）。
  - 1 个 `call __alloca_probe`：`0x504639`（owner `__write_nolock`，`mov eax,0x1AE4; call 0x4E7480`，**固定帧**）。
  - 另有 2 条 `jmp 0x4E7480`（`0x4EEB31`、`0x4EEB47`）是 `__alloca_probe_16`/`__alloca_probe_8` wrapper 的尾跳，不是调用点。
- 为了排除“collapsed 里还有漏掉的调用点”，又对**整段 `.text` 原始字节**扫描 `E8 rel32`，目标为 `0x4E7480`/`0x4EEB20`/`0x4EEB36`：**命中恰好 49 个**，与“39 展开 + 10 collapsed”的集合完全一致、额外为 0（`scan.py` 输出 `extra not in known [] n= 0`）。因此：**49 是 `.text` 内直接 `E8 call` 的完整数（不是上界/下界）；未见间接调用或取址调用 probe**（全文搜 `__alloca_probe` 也无 `offset` 引用）。

| 形态 | `.lst` 展开 | collapsed 重解码 | 合计 | 判定 |
|---|---:|---:|---:|---|
| `call __alloca_probe_16`（动态 alloca） | 29 | 9 | **38** | 每站 EAX 非常量；21 个函数 |
| `call __alloca_probe`（固定帧探测） | 10 | 1 | **11** | 每站 EAX 立即数；11 个函数 |
| 合计直接调用 | 39 | 10 | **49** | 31 个函数（`sub_4DA000` 两类都含，去重 31） |
| `call __alloca_probe_8` | 0 | 0 | 0 | 只有定义 |
| wrapper 尾 `jmp __alloca_probe` | 0 | 2 | 2 | 0x4EEB31 / 0x4EEB47，不是调用点 |

**与审计的差异（明确）**：审计 §2.5 「10 个固定 `__alloca_probe`、29 个动态 `_16`，合计 39 点/22 函数」是**只统计 `.lst` 展开视图**的结果。把 collapsed（审计自己在别处强调必须补）纳入后是 **49 点/31 函数**。审计点名的 `sub_4D9AC0`/`sub_4E2130` 等没有变，但数量和函数集合都只增（新增都在 collapsed CRT/Concurrency）。

#### 1.1.2 29 个「EAX 是计算值」站点（审计清单，逐站核实）

所有 29 站的 EAX 都不是立即数；分类如下（EA = 调用点，owner = 所在函数；`eax` 来源是调用点紧邻的指令）：

| 所属函数 | 调用点 EA | EAX 来源（调用点） | 判定 |
|---|---|---|---|
| `sub_4D9AC0` | `0x4D9B28` | `lea eax, ds:0[edi*4]`；`edi` 来自对象字段（`[ebx+4]` 链） | 动态 |
| `sub_4D9AC0` | `0x4D9B99` | `mov eax,[ebp+Size]`；`Size` 在 `0x4D9B25` 存为 `4*edi` | 动态 |
| `sub_4DA000` | `0x4DA023` | `mov eax,[ebp+arg_4]`，`add eax,eax` ×2 → `4*arg_4` | 动态（同函数另有固定探测 `0x4DA008`，见 §1.1.3） |
| `sub_4DB810` | `0x4DB82F` | `lea esi,ds:0[ebx*4]`（`ebx=[ebp+arg_8]`），`mov eax,esi` | 动态 |
| `sub_4DB810` | `0x4DB838` | `eax=esi`（同上） | 动态 |
| `sub_4DBAE0` | `0x4DBAFF` | `lea ebx,ds:4[ebx*4]`（`ebx=arg_0`），`mov eax,ebx` → `4*arg_0+4` | 动态 |
| `sub_4DBAE0` | `0x4DBB08` | `eax=ebx`（同上） | 动态 |
| `sub_4DBAE0` | `0x4DBB11` | `eax=ebx`（同上） | 动态 |
| `sub_4DBAE0` | `0x4DBB22` | `mov eax,[ebp+arg_0]`; `lea eax,4[eax*4]` | 动态 |
| `sub_4DBAE0` | `0x4DBB34` | `mov eax,[ebp+arg_0]`; `lea eax,4[eax*4]` | 动态 |
| `sub_4DC7D0` | `0x4DC7F2` | `mov edi,[eax]`（`eax=arg_0`），`lea eax,ds:0[edi*4]` | 动态 |
| `sub_4DC9C0` | `0x4DC9E5` | `mov ebx,[edi+0x28]`，`lea eax,ds:0[ebx*4]` | 动态 |
| `sub_4DD1B0` | `0x4DD208` | `mov esi,[ecx+0x200]`（`ecx=[esi+4]`），`lea eax,ds:0[esi*4]` | 动态 |
| `sub_4DD310` | `0x4DD33B` | `mov ebx,[eax+4]`；`mov esi,[ebx+0x200]`；`lea eax,ds:0[esi*4]` | 动态 |
| `sub_4E0DC0` | `0x4E0DF3` | `mov eax,[edi]`，`add eax,eax` ×2 → `4*[edi]` | 动态 |
| `sub_4E16D0` | `0x4E16FA` | `mov eax,[ebp+arg_C]`; `cdq; idiv [arg_0]`; `lea esi,ds:0[eax*4]` | 动态 |
| `sub_4E16D0` | `0x4E1704` | `eax=esi`（同上，`4*(arg_C / [arg_0])`） | 动态 |
| `sub_4E2130` | `0x4E2170` | `eax=edi=4*[ebx+4]`（`ebx` 来自 `[esi+0x40]` 链） | 动态 |
| `sub_4E2130` | `0x4E21B7` | `mov eax,[ebx+4]; add eax,eax; add eax,eax` | 动态 |
| `sub_4E2130` | `0x4E2628` | `mov eax,[ebx+4]; add eax,eax; add eax,eax` | 动态（循环内，`loc_4E2615`） |
| `sub_4E2130` | `0x4E2633` | `eax=[ebp+var_8]`，该槽存 `4*[ebx+4]` | 动态（循环内） |
| `sub_4E2130` | `0x4E263E` | 同上 | 动态（循环内） |
| `sub_4E2130` | `0x4E2649` | 同上 | 动态（循环内） |
| `sub_4E2130` | `0x4E26F3` | `eax=[ebp+var_40]`（由 `4*var_48>>1` 计算；循环 `loc_4E26F0`） | 动态（循环内） |
| `sub_4E2A30` | `0x4E2A73` | `mov edi,[ecx+4]; lea esi,ds:0[edi*4]; mov eax,esi` | 动态 |
| `sub_4E2A30` | `0x4E2A7D` | `eax=esi`（同上） | 动态 |
| `sub_4E2A30` | `0x4E2A87` | `eax=esi`（同上） | 动态 |
| `sub_4E2A30` | `0x4E2A91` | `eax=esi`（同上） | 动态 |
| `sub_4E3EE0` | `0x4E3F28` | `mov esi,[ebp+arg_C]; lea eax,ds:0[esi*4]` | 动态 |

**结论**：29 站全部是真正由参数、对象字段、调用返回值或循环局部计算出来的动态大小，不是编译器常量；`sub_4E2130` 的多个站点/循环会**多次移动 ESP**（典型的 Guest alloca-in-loop），lowering 必须按“每次调用后 ESP 下移、函数返回时才整体恢复”建模，而不是一个函数一个 `alloca`。

#### 1.1.3 10 个固定 `__alloca_probe` + collapsed 新发现的 1 个

| 所属函数 | 调用点 EA | 调用前 EAX 立即数 | 位置 |
|---|---|---|---|
| `sub_401100` | `0x401116` | `0xD450` | 序言（EH 注册后） |
| `sub_43E9F0` | `0x43EA07` | `0x27F4` | 序言 |
| `sub_454A20` | `0x454A36` | `0x10020` | 序言 |
| `sub_457CE0` | `0x457CF6` | `0xD460` | 序言 |
| `sub_45F1B0` | `0x45F1C6` | `0xD4AC` | 序言 |
| `sub_484760` | `0x484776` | `0x2034` | 序言 |
| `sub_491060` | `0x491076` | `0x1378` | 序言 |
| `sub_499290` | `0x4992A6` | `0xDD9C` | 序言 |
| `sub_4B06D0` | `0x4B06D8` | `0x1670` | 序言 |
| `sub_4DA000` | `0x4DA008` | `0x7F34` | 序言（同函数 `0x4DA023` 还有动态 `_16`） |
| `__write_nolock`（**collapsed，新发现**） | `0x504639` | `0x1AE4` | 序言；owner 0x50462F，caller `__write` |

这 11 个都是固定帧探测，不是动态 alloca。

#### 1.1.4 collapsed 新发现的 9 个动态 `_16` 站点

| 所属函数（collapsed owner） | 调用点 EA | EAX 来源 | 判定 |
|---|---|---|---|
| `_strupr_s_l_stat` | `0x4EA032` | `lea eax,[ecx+8]`（前置 `cmp eax,0x400` 分支） | 动态 |
| `Concurrency::details::_TaskCollection::_FullAliasWait` | `0x4EAB69` | `lea eax,[edi*4+0xC]` | 动态 |
| `Concurrency::event::set` | `0x4EF17D` | `lea eax,[ecx*4+8]` | 动态 |
| `__crtGetStringTypeA_stat` | `0x4F99F3` | `lea eax,[edi+edi+8]` | 动态 |
| `__crtLCMapStringA_stat` | `0x4F9F04` | `lea eax,[edi+edi+8]` | 动态 |
| `__crtLCMapStringA_stat` | `0x4F9FBE` | `lea eax,[edi+edi+8]` | 动态 |
| `__crtGetLocaleInfoA_stat` | `0x508477` | `lea eax,[ecx+ecx+8]` | 动态 |
| `Concurrency::details::SchedulingNode::CheckForNewOwningRing` | `0x508605` | `eax=[eax+0x24]; shl eax,2` | 动态 |
| `__ExceptionPtr::_RethrowException` | `0x50C579` | `edi=[esi+0x14]; mov eax,edi` | 动态 |

这些新增点都在 CRT/Concurrency（不是主渲染业务）；如果实现选择“替换 CRT/ConcRT”则可能不必逐点 lower，但这需要产品裁决（见 §1.7/§2）。

#### 1.1.5 三个 probe 本体的字节级重解码

`__alloca_probe`（0x4E7480，43 字节，`.lst` collapsed；这里按 PE 字节解码）：

```text
0x4E7480 push ecx
0x4E7481 lea  ecx,[esp+4]
0x4E7485 sub  ecx,eax
0x4E7487 sbb  eax,eax
0x4E7489 not  eax
0x4E748B and  ecx,eax
0x4E748D mov  eax,esp
0x4E748F and  eax,0xFFFFF000
0x4E7494 cmp  ecx,eax
0x4E7496 jb   0x4E74A2
0x4E7498 mov  eax,ecx
0x4E749A pop  ecx
0x4E749B xchg esp,eax
0x4E749C mov  eax,[eax]
0x4E749F mov  [esp],eax
0x4E74A1 ret
0x4E74A2 sub  eax,0x1000
0x4E74A7 test dword ptr [eax],eax
0x4E74A9 jmp  0x4E7494
```

`__alloca_probe_16`（0x4EEB20，22 字节）：

```text
0x4EEB20 push ecx
0x4EEB21 lea  ecx,[esp+8]
0x4EEB25 sub  ecx,eax
0x4EEB27 and  ecx,0xF
0x4EEB2A add  eax,ecx
0x4EEB2C sbb  ecx,ecx
0x4EEB2E or   eax,ecx
0x4EEB30 pop  ecx
0x4EEB31 jmp  0x4E7480
```

`__alloca_probe_8`（0x4EEB36，22 字节）只有对齐掩码和外层 `lea` 偏移不同（`and ecx,7`、`lea ecx,[esp+8]`、`sbb/or`），也跳 `__alloca_probe`；AGE 内 0 调用点（[已核] raw E8 与 `.lst`/collapsed 均无）。

**判读**：这些不是普通的“栈探测”符号调用，而是**动态改写 ESP 的 probe**：`_16`/`_8` 先把 EAX 向上取整到 16/8 的倍数，再 `jmp __alloca_probe`；后者探测页保护（每 0x1000 触碰一次）并 `xchg esp,eax` 把 ESP 降到 EAX（新栈顶），然后 `ret` 到新的栈顶。函数随后以 `mov reg,esp` 取缓冲区地址。**没有 `__chkstk` 符号**（AGE `.lst` 0 行；`_chkstk`/`__chkstk` 0 行）；这份二进制用 `__alloca_probe` 家族承担固定/动态探测。固定帧探测调用与动态 alloca 在形态上清楚可分：前者 `mov eax,imm; call __alloca_probe`，后者 `eax` 运行时计算 + `call __alloca_probe_16`。

#### 1.1.6 可达性（静态，区分直接边与间接路径）

- `graph.py` 用 `.lst` 展开 + collapsed 重解码的所有直接 `call` 边，从 `_WinMain@16` 出发做反向 BFS（只跟直接边）：到达 **755** 个函数，其中 alloca owner 只有：
  - `sub_401100`（固定探测）
  - `sub_454A20`（固定探测）
  - `sub_499290`（固定探测）
  - `sub_4B06D0`（固定探测）
  - 动态 owner 一个都没有直接从 `_WinMain@16` 到达。
- 直接调用链（`disasm-fn impact --up`，权威直接边）：
  - `sub_401100 ← sub_455750 ← sub_414AC0 ← _WinMain@16`
  - `sub_454A20 ← sub_415640 ← _WinMain@16`
  - `sub_499290 ← _WinMain@16`（0x4BAF3C）
  - `sub_4B06D0 ← sub_4B4040/sub_4B4460 ← ... → _WinMain@16`
- 动态 owner 的间接路径（[已核] 静态；运行期 [待核]）：
  - `sub_4D9AC0` ← `sub_4D7BA0` ← `sub_4D8180` ← `sub_48C950`/`sub_48CF70` ← `sub_48CD80`/`sub_48CE00`；`sub_48CD80` 有取址证据 `data:??_7OggStream@@6B@`（OggStream vtable）。`sub_4DA000` 链多一层 `sub_4DAE30`。
  - `sub_4DB810` ← `sub_4DB9B0` ← `sub_4DC9C0`/`sub_4E2130` 簇；`sub_4DBAE0` ← `sub_4DC7D0`；`sub_4DC7D0`/`sub_4DC9C0`/`sub_4DD1B0`/`sub_4DD310`/`sub_4E0DC0` ← `sub_4E2130` 簇。`sub_4E2130`、`sub_4E2A30` **没有直接调用者**，取址在同一张函数指针表 `0x55908C`（表项 0x4E1DE0/0x4E1F30/0x4E1DB0/**0x4E2130**/**0x4E2A30**）；表指针 `off_5530F4` 在 `sub_4D8980`(0x4D89D6)/`sub_4D8CB0`(0x4D8E72)/`sub_4D90C0`(0x4D91F7) 被索引，而这些函数又挂在 OggStream 调用链下（`sub_4D8CB0` ← `sub_4D8F60` ← `sub_48C950`/`sub_48CF70`）。
  - `sub_4E16D0` 无直接调用者，取址在 `0x4E40FB: push offset sub_4E16D0`（0x4E40C0 起的 label-only 函数），作为回调传给 `sub_4E3EE0`；`sub_4E3EE0` ← `sub_4E4370`（`off_5590C0` 取址表）。
  - 既有文档 `docs/03-emulator/design-notes.md` 记 `sub_4E2A30` 为 libvorbis `mapping0_inverse`；`audio-feasibility.md` E11 记 `'AOGG' → OggStream`。这支持上述簇是音频解码路径，但不等于运行期证据。
- collapsed 动态点（`_strupr_s_l_stat`、`__crt*_stat`、`__write_nolock`、ConcRT 等）属于 CRT/ConcRT；`__write_nolock` ← `__write`；这些不是主渲染直接路径（[推断]）。`__crtGetStringTypeA_stat`/`__crtLCMapStringA_stat`/`__crtGetLocaleInfoA_stat` 是 locale/字符串 CRT；`_TaskCollection`/`event::set`/`SchedulingNode` 是 ConcRT；`__ExceptionPtr::_RethrowException` 是 exception_ptr（审计已说无业务调用证据）。
- **可达性结论**：固定帧 alloca 的 4 个函数有直接 `_WinMain` 路径；动态 alloca 全部在音频 codec（13 业务函数）或 CRT/ConcRT（8 函数），运行期是否在“正常游玩”触发取决于是否播放 AOGG/BGM/语音以及 locale/ConcRT 路径是否使用。**静态可达 ≠ 运行期可达**；需运行期验证（§2）。特别地，`sub_4E2130`/`sub_4E2A30` 不是直接调用，而是表项间接调用；`sub_4E16D0` 是回调取址。

#### 1.1.7 对方案的含意（事实+选项，不在本报告裁决）

- 现有方案 §1.3 的文字“`__alloca_probe_16` 的 29 点 / 10 个固定 probe”需要按本报告更新为 **38 动态 + 11 固定，49 点/31 函数**；否则“动态 alloca 只在 22 函数”会漏掉 CRT/ConcRT 的全部 collapsed 点。
- 形状上可**机械识别**：`call` 目标 = `0x4EEB20`/`0x4E7480`，固定探测前一条是 `mov eax,imm`，动态探测前 `eax` 非常量。固定探测与动态 alloca 可分开处理。
- 选项：
  1. **lower 为宿主动态栈分配**：若采用“host 栈在 4G arena”，把动态 `_16` + 随后的 `mov reg,esp` 合并为 host `alloca`/`_alloca` 的返回值，按 guest 的 16 字节对齐和 ESP 下移语义保持；固定帧探测可由宿主帧（或 host 探测器）承担。代价：宿主编译器自己会发 `__chkstk`/`___chkstk_darwin`（见 §1.7），需要 arena 内 guard/栈界；循环内多次 alloca 必须保持累积语义；`mov reg,esp` 的翻译需要一个“当前 host 栈指针”通道（C++ 不能可移植地直接读 RSP），否则会重新引入 guest ESP 状态。
  2. **替换/不翻译受影响函数**：CRT/ConcRT 的 8 函数可由宿主等价码替代（locale/写入/ConcRT 语义仍要一致）；音频 Ogg/Vorbis 的 13 函数若替换，等于重写解码器（旧 native override 机制已删除，不能沿用“某函数 native 化”的老路），属于更大承诺。
  3. **生成期 abort**：对任何动态 alloca 站点/函数拒绝生成。事实是动态站点全在音频/CRT/ConcRT，若首版不支持音频/CRT，可作为明确边界；但对“完整游戏正常路径”会阻碍 BGM/语音（[推断]）。
  4. **独立 arena 动态栈/平行 ESP**：可行但正是用户 2026-12-17 想避免的额外栈状态，且与 §1.3 “无 guest ESP/EBP”冲突；只有在 host 栈在 arena 的平台实验失败时才值得讨论。
- 这 49 点的**直调**完整但**运行期**需要验证；不是每站都需单列（形状统一），但 loop/多 alloca 函数（如 `sub_4E2130`）不能只做一个 `alloca`。

### 1.2 `fuzzy-sp`：`sub_479A80` / `sub_4B0360`

#### 1.2.1 形态（`.lst` 展开 + collapsed 同型）

`sub_479A80`（0x479A80..0x479E33）序言/尾声：

```text
0x479A80 push ebx
0x479A81 mov  ebx,esp
0x479A83 sub  esp,8
0x479A86 and  esp,0FFFFFFF0h
0x479A89 add  esp,4
0x479A8C push ebp
0x479A8D mov  ebp,[ebx+4]        ; 读入返回地址（entry ESP+0）
0x479A90 mov  [esp+0Ch+var_8],ebp ; 写到新建 EBP 帧的 [ebp+4] 槽
0x479A94 mov  ebp,esp
0x479A96 sub  esp,0A8h
...
0x479E21 mov  ecx,[ebp-4]
0x479E24 pop  edi
0x479E25 xor  ecx,ebp
0x479E27 pop  esi
0x479E28 call sub_4E73EB
0x479E2D mov  esp,ebp
0x479E2F pop  ebp
0x479E30 mov  esp,ebx
0x479E32 pop  ebx
0x479E33 retn 4
```

`sub_4B0360`（0x4B0360..0x4B0696）是同一模板（`and esp,0FFFFFFF0h` @0x4B0366；`mov ebp,[ebx+4]` @0x4B036D；`sub esp,328h`；尾声 `mov esp,ebx` @0x4B0693）。

两侧都没有 `fs:0`/EH 注册；`__except1`、`__except2`、`__87except`（collapsed，0x505AF0/0x505BBA/0x506F87）有**同样的 `push ebx; mov ebx,esp; ... and esp,-16; ... mov ebp,[ebx+4]; mov [esp+4],ebp; ... ` 模板**，所以 fuzzy-sp-like 在 AGE 至少 **5 个**（2 个业务 + 3 个 CRT 异常 helper），不是审计所说的“全 AGE 仅 2 个”。审计的 2 是 `.lst` 中带 `Attributes: fuzzy-sp` 的 `proc near`；collapsed 的 3 个没有 attribute 行，但重解码后序言一致。

#### 1.2.2 它是什么（事实、推断与反证）

- **不是 CRT**：`sub_479A80` 的调用方 `sub_47A0A0` 遍历 frame tree，代码里调用 `dword_55DA00` 设备 vtable（含 `+0x104`/`+0x114`/`+0x134` 等）并 `DrawSubset`；既有 `docs/03-emulator/residual-api/3d-gap.md` 明确把它列为 3D mesh container 的逐帧状态/DrawSubset 站点。`sub_4B0360` 调用 `D3DXMatrixOrthoLH`、`sub_4AAEC0`、`sub_4A07F0` 等，既有 `docs/02-engine/spec-audit-2026-10.md` 把它列为 Live2D 模型条目/发射器。两者是游戏业务函数 [已核 通过代码/调用/文档；语义细节按既有登记]。
- **不是 setjmp/context save**：`.c` 自报 `bad sp value at call` 和 `could not find valid save-restore pair for ebp/edi/esi`；`__userpurge` 的 `a2@<ebp>`、`v25[0]=a2; v25[1]=retaddr` 是 Hex-Rays 在 bad sp 下把这些槽当参数/上下文。实际：
  - 函数体内没有 `[ebp+4]` / `[ebp+0]` 的后续读取（区间 grep 没有 `[ebp+...]` 的 arg 形式；`retaddr` 副本写入后未读）；
  - `sub_479A80`/`sub_4B0360` 没有 `fs:0`、没有 `__CxxFrameHandler3`/`__unwind`/EH chunk；
  - 返回路径是普通的 `mov esp,ebx; pop ebx; retn 4`，不是长跳/上下文恢复；
  - 无 `setjmp`/`longjmp`（§1.5）。
  ⇒ 形态是 **MSVC x86 的 16 字节栈对齐序言**（为了对齐栈，需先 `and esp,-16`，再重建 EBP 帧与返回地址槽，供 EBP 链/栈回溯使用）；“保存 retaddr”只是把原返回地址复制到标准 `[ebp+4]` 槽。没有证据表明该副本参与异常/续接；`.c` 的 48 参数调用是 decompiler 在 bad-sp 下的误读，实际 `call edx` 前是 `push esi/push edi`（寄存器保存）加 4 个参数 push（0x479AB0..0x479AC7）。
- **非标准点**：
  - 显式 `and esp,-16`、`mov esp,ebx`、`mov ebp,[ebx+4]`、`mov [esp+4],ebp`：超出普通 `push ebp; mov ebp,esp; sub esp,imm` 帧；
  - **EBX 栈参数访问**：`sub_479A80` 在 0x479AAD `mov edi,[ebx+8]`（读首个栈参数）；`sub_4B0360` 在 0x4B038E/0x4B03AE/0x4B0651 `lea eax/ecx,[ebx+8]`（取首个栈参数地址，传给 `sub_4AAEC0`）。这比“读 retaddr”更重要：新方案的 host ABI 参数若在寄存器/宿主栈，`&arg` 必须物化到 4G arena；`sub_4B0360` 是明确的 **address-taken stack argument**。
  - 16 字节栈对齐可能用于局部数组/D3DX/D3D 调用；沿用 host 栈在 arena 时，宿主编译器对 local 的对齐是否满足 guest 对该指针的对齐要求，需要逐调用点核对（[待核]）。

#### 1.2.3 谁调用/是否可达

- `sub_479A80`：直接调用方只有 `sub_47A0A0`（`call @0x47A0B4`）；`disasm-fn impact --up 0x479A80` 显示 `sub_479A80 ← sub_47A0A0 ← sub_47A190 ← (sub_478990/sub_49E700) ← ... ← sub_4B4040 ← ... ← _WinMain@16`（深度 7 到 `_WinMain@16`）。[已核 静态]
- `sub_4B0360`：直接调用方 `sub_4B06D0`（7 次）、`sub_4B4040`、`sub_4B4460`；`impact --up 0x4B0360` 到 `_WinMain@16` 深度 3（经 `sub_4B06D0`/`sub_4B4040`/`sub_4B4460` 的上游）。[已核 静态]
- 两者均无取址记录（除直接 call）；不是通过 vtable 间接进入。**正常游玩路径**：按既有文档，`sub_479A80` 是 3D mesh container 逐帧路径，`sub_4B0360` 是 Live2D 模型发射路径；都是渲染正常路径（但“是否每一个具体场景必达”需运行期确认 [待核]）。
- 这 2 个业务函数都在正常渲染路径（[推断]；静态可达，是否每个场景必达 [待核]）；因此**不应把“abort 这 2 个函数”当作无痛默认策略**（除非首版不支持 3D/Live2D）。

#### 1.2.4 对「函数 = host 函数」的影响与选项

- 如果按指令直译序言，就会把 `esp`/`ebp` 变成 guest 状态，与 §1.3/§1.5 的“函数=host 函数、无 guest ESP/EBP”冲突；而 `sub_479A80`/`sub_4B0360` 的函数体又用 EBP 做局部寻址、EBX 做栈参数寻址。可行方向是**模式识别后重写**：把 EBP 局部/参数映射为 host 局部/参数，把 `[ebx+8]` 映射为 caller 传入的 host 参数或物化参数，去掉 `and esp`/retaddr 副本；host ABI 的返回/调用由编译器处理。
- 该重写需要：
  1. 识别 **fuzzy-sp 模板**（不只 `.lst` 的 2 个；collapsed 中 3 个 CRT 也要识别）；
  2. 处理 `[ebx+8]` 读取与 `lea [ebx+8]` 取址：对 `sub_4B0360` 至少要让被调用方拿到一个 **4G arena 内稳定地址**（参数物化）；
  3. 保留 guest 行为需要的 16 字节对齐（至少对被取址/传出的局部和其分派目标核对）；
  4. 不把 `retaddr` 副本当语义值；但若实现要支持“EBP 链/栈回溯”，需决定是否保留 host frame 信息（本报告不裁决）。
- 选项（事实+影响）：
  - **机械识别 + lower**：可覆盖 2 个业务 + 3 个 CRT（若翻译 CRT）的同一模板；代价是参数物化/对齐校验。无证据显示需要上下文保存，因此不建议按 setjmp 类处理。
  - **单独评估/逐函数 lower**：若无法从模板推出 `&栈参数` 的 arena 布局，可只对 5 个函数逐个人工处理（但方案禁止按 EA 特判的通用规则；这里是形状识别，不是 EA 特判）。
  - **abort**：如果对未识别 ESP 改写统一 abort，首版会挡掉这两个正常渲染函数（以及 CRT 的 3 个 helper）；属于明确的产品取舍。
  - **保留 guest ESP/EBP 执行**：要把这 5 个函数放回老状态机/上下文模型，与 redesign 目标冲突。
- **审计不一致**：审计 §2.7/C3 说“全 AGE 仅 2 个 fuzzy-sp、按 `.lst` 展开”；collapsed 补出 3 个 CRT 同型，并且 2 个业务函数有 `[ebx+8]` 栈参数访问/取址（审计只提读 `[ebx+4]` retaddr、`.c` bad sp）。`sub_4B0360` 的 `lea [ebx+8]` 是新方案必须计入的物化条件（与方案 §1.3 的 `&arg` 一般条款一致，但这里是 `fuzzy-sp` 具体实例）。

### 1.3 显式 ESP/EBP、`pushad/popad`、`__RTC_*`、`__chkstk`

#### 1.3.1 计数（`.lst` 展开 + collapsed 重解码）

口径：`.lst` 展开指令 + collapsed 区间按 PE 字节线性重解码（capstone）；指令级计数是**下界**（两个 collapsed 函数 `_memcpy`/`_memcpy_0` 的解码在 298/865 字节处停止，见 §4；也可能有未解码数据/噪声）。表中每个非标准 EA 的 owner 都核对过；没有把明显的数据/对齐噪声计入。`pushad/popad` 在两个口径下都是 0。

| 形态 | `.lst` 展开 | collapsed | 合计 | 说明/界 |
|---|---:|---:|---:|---|
| `mov ebp,esp`（标准序言） | 2,829 | 785 | 3,614 | 标准序言；下界 |
| `mov esp,ebp`（标准尾声） | 2,343 | 14 | 2,357 | 标准尾声；下界 |
| `leave` | 33 | 350 | 383 | 标准尾声（CRT 很多）；下界 |
| `pop ebp` | 4,204 | 506 | 4,710 | 标准尾声；下界 |
| **`and esp,imm`** | **2** | **12** | **14** | 见 §1.3.2；下界 |
| **`mov esp, <非 ebp>`** | **2** | **19** | **21** | 2 fuzzy 尾声 + 16 `mov esp,[mem]` + 3 `mov esp,ebx`（CRT 异常 helper）；下界 |
| └ `mov esp, dword ptr [mem]` | 0 | 16 | 16 | 16 个都是 EH/CRT 栈恢复；e.g. 0x4E702F `_JumpToContinuation`；下界 |
| `push esp` | 0 | 0 | 0 | [已核] |
| `pop esp` | 0 | 0 | 0 | [已核] |
| `xchg esp,eax` | 0 | 1 | 1 | `__alloca_probe` @0x4E749B；下界 |
| `xchg [esp],eax` | 0 | 1 | 1 | `sub_4E7039` @0x4E703B；下界 |
| **`mov ebp, <非 esp>`** | **2** | **17** | **19** | 2 fuzzy（`mov ebp,[ebx+4]`）+ 17 EH/CRT（`__EH_prolog3*`、`_JumpToContinuation`、`_CallSettingFrame`、`__local_unwind4`、`_seh_longjmp_unwind4`、`_EH4_*`、`__unwind_handler`、`__87except` 等）；下界 |
| `pushad`/`popad`/`pusha`/`popa` | 0 | 0 | 0 | [已核] |
| `[esp]`（精确内存操作数） | 7 | 187 | 194 | 大多是 x87/CRT ABI 的保存/恢复；不是每个都“特殊”；下界 |
| `[esp ± disp]` 任意内存操作数 | 1,133 | 668 | 1,801 | 包含大量标准栈寻址/调用传参/varargs；下界 |
| `lea esp,[esp+0]` / `lea esp,[esp]` | 210 | 5 | 215 | 标准 NOP 填充；下界 |
| `lea esp,[esp+8]` | 0 | 17 | 17 | 栈调整（collapsed CRT/异常 helper）；下界 |
| `lea esp,[ebp-...]` | 17 | 8 | 25 | 帧恢复/栈对齐尾声；下界 |
| `lea reg,[esp...]`（目的不是 esp） | 0 | 19 | 19 | 例如 `__alloca_probe` 的 `lea ecx,[esp+4]`、CRT 局部地址；下界 |

说明：
- 审计 §2.7/§C3 的“`and esp,-16` 2 处、`mov esp,[mem]` 0 处、`lea esp,[esp+0]` 210 处”**只对 `.lst` 展开成立**。collapsed 重解码新增 `and esp` 12 处、`mov esp,[mem]` 16 处、`mov esp,ebx` 3 处、`lea esp,[esp+8]` 17 处、`lea esp,[ebp-...]` 8 处。这是本次最重要的口径反证之一。
- `__RTC_*`：**AGE 0**（`.lst` 与 `.c` 里 `__RTC_CheckEsp`/`_RTC_CheckStackVars`/`_RTC_framedesc`/`_RTC_AllocaHelper` 都 0；`grep __RTC` `.c` 也 0）；**AGERC 有 `/RTC`**（独立 `grep` AGERC `.lst`：`__RTC_CheckEsp` 940 行、其中 `call j___RTC_CheckEsp` **938** 行；`_RTC_CheckStackVars` 41 行；`_RTC_AllocaHelper` 2 行/`jmp @_RTC_AllocaHelper@12` 1 条；`_RTC_framedesc` 64 行）。审计说的 938 对应 call 站点数，数得上；但 `_RTC_CheckStackVars`/`AllocaHelper` 的“行数 vs call 数”口径要说明。AGE 没有 `/RTC`，所以这些检查不是 AGE 的翻译障碍；AGERC 延后研究（§5.1）时按“识别/丢弃或映射”处理。
- `__chkstk`：**无符号**（AGE 0 / AGERC 0；`_chkstk` 0）。动态探测详情见 §1.1.5；`_16`/`_8` wrapper 只是对齐后尾跳 `__alloca_probe`。这也是“动态 `__chkstk` 的细节”在本二进制里的实际形态：不是单独的 `__chkstk` 助手，而是 `__alloca_probe` 家族。

#### 1.3.2 `and esp` 的 14 个站点（全部 EA）

| EA | owner | 形态 |
|---|---|---|
| `0x479A86` | `sub_479A80`（业务 fuzzy-sp） | `and esp,0FFFFFFF0h` |
| `0x4B0366` | `sub_4B0360`（业务 fuzzy-sp） | `and esp,0FFFFFFF0h` |
| `0x4E82CF` | `__ftol2_sse` | `and esp,0xfffffff8` |
| `0x4E82FC` | `__ftol2` | `and esp,0xfffffff0` |
| `0x4F2916` | `__CIpow_pentium4` | `and esp,0xfffffff0` |
| `0x4F9AF6` | `__CIcos_pentium4` | `and esp,0xfffffff0` |
| `0x4F9CA6` | `__CIsin_pentium4` | `and esp,0xfffffff0` |
| `0x502AF6` | `__CIlog_pentium4` | `and esp,0xfffffff0` |
| `0x503AD6` | `__CIatan_pentium4` | `and esp,0xfffffff0` |
| `0x505AF7` | `__except1`（CRT，fuzzy-like） | `and esp,0xfffffff0` |
| `0x505BC1` | `__except2`（CRT，fuzzy-like） | `and esp,0xfffffff0` |
| `0x5060A6` | `__CIexp_pentium4` | `and esp,0xfffffff0` |
| `0x506366` | `__CIacos_pentium4` | `and esp,0xfffffff0` |
| `0x506F8E` | `__87except`（CRT，fuzzy-like） | `and esp,0xfffffff0` |

- 12 个 collapsed 中：3 个是 fuzzy-sp-like（`__except1/2/__87except`），9 个是 CRT 数学/转换对齐（`__ftol2_sse`、`__ftol2`、`__CI*_pentium4`）。如果 CRT 走替换/宿主实现，这 9 个可以随 CRT 处理；若翻译，它们是 MSVC stack-align，需按 host 对齐规则映射。**不能只把 `and esp` 当成那 2 个业务函数**。

#### 1.3.3 `mov esp,[mem]` 的 16 个 owner（非标准栈恢复，全部 collapsed）

`_JumpToContinuation`(0x4E702F `mov esp,[ebx-4]`)、`TranslatorGuardHandler`(0x4E7265 `mov esp,[ebx+1c]`)、`__ArrayUnwind`(0x4E785D)、`__callthreadstartex`(0x4EA351)、`___tmainCRTStartup`(0x4EDBB4)、`___RTtypeid`(0x4EE503)、`___RTDynamicCast`(0x4EE8CA)、`___FrameUnwindToState`(0x4EFDC0)、`___DestructExceptionObject`(0x4EFEA5)、`CallCatchBlock`(0x4F0040)、`___BuildCatchObjectHelper`(0x4F02B2)、`___BuildCatchObject`(0x4F034B)、`terminate`(0x4F0E84)、`_inconsistency`(0x4F0ED4)、`__IsNonwritableInCurrentImage`(0x5052DE)、`___set_fpsr_sse2`(0x505D81)。

- 这些是 MSVC EH/unwind/RTTI/CRT 栈恢复模式，**不是业务显式栈指针**。新方案把 C++ EH 映射为 host 异常，这类 EH/CRT helper 应作为**替换/内建**处理（若翻译，就会直接碰到 guest ESP/EBP 语义）；它们不应与业务函数的 `and esp` 混为一谈。
- `mov esp,ebx` 的 3 个 collapsed owner 是 `__except1`/`__except2`/`__87except`（与 fuzzy-like 一对）；2 个展开 owner 是 `sub_479A80`/`sub_4B0360`。`mov esp,ebx` 是这些 prologue 的尾声。

#### 1.3.4 `[esp]` 与标准帧寻址

- `[esp]` 精确操作数在展开中只有 7 处（`0x499B43`、`0x4DA576`、`0x4DA5B3`、`0x4DA5EF`：x87 `fstp qword [esp]`；`0x4E6AD5` `fstp dword [esp]`；`0x4E82E8` `fnstcw word [esp]`；`0x51C2B3` `mov [esp],offset …` 的 atexit destructor）；collapsed 187 处主要是 x87/SSE/CRT 的 ABI 保存/恢复。`[esp]` 作为“显式栈指针”的计数存在，但**大多数是标准编译器 ABI 形态**，不能直接把 194 当成“特殊业务函数数”。真正需要注意的非标准 ESP/EBP 已列在 §1.3.1–§1.3.3。
- `[esp ± disp]` 的 1,801 处包含大量正常 FPO 局部访问、调用传参、varargs；不能当作异常形态。
- 明确排除的标准形态：`push ebp; mov ebp,esp; sub esp,imm` / `mov esp,ebp; pop ebp; ret` / `leave` / `lea esp,[esp+0]`（NOP）/ `[ebp±…]` 帧寻址 / `push`/`pop` 的参数/保存。

### 1.4 GS cookie / `dword_559A68`

#### 1.4.1 审计形态复算

- `dword_559A68`（`seg002:00559A68 dword_559A68 dd 0BB40E64Eh`，在 `seg002` 不是 `.data`；初始值 0xBB40E64E）：
  - 全 `.lst` `grep -c dword_559A68` = **954** 行 = **953 条指令引用** + **1 条数据定义**。这正好对上审计的 954。
  - 953 条指令引用（展开）：`mov eax, ds:dword_559A68` 952 条 + `cmp ecx, ds:dword_559A68` 1 条。
  - 合并 collapsed：再找到 56 条引用（51 条 `mov eax, dword ptr [0x559a68]`、2 条 `xor esi, [0x559a68]`、2 条 `push 0x559a68`、1 条 `mov [0x559a68],esi`；这 56 条 owner 为 `___security_init_cookie`、`Concurrency::details::Security::InitializeCookie`、`SEH_505240` 等）；所以**指令级总引用 1,009 条 + 1 条数据定义**。
- `xor reg, ebp`：展开 **1,520**（与审计一致）；collapsed +82 = **1,602**；其中 `xor eax,ebp` 996、`xor ecx,ebp` 605、`xor ebp,ebp` 1（0x506E25，**不是 cookie**），所以 cookie 相关 EBP XOR = 1,601，非 cookie 的 1 条要剔除。
- `call sub_4E73EB`：展开 **1,144** 条（`grep -c 'call    sub_4E73EB'` = 1,144；函数定义/注释另有 3 行，所以按“行”总数是 1,147）。collapsed +129 = **1,273**。**审计写 1,145；本次独立工具无法复现 1,145（展开 1,144、合并 1,273），记录为不一致（差 1）**。
- `sub_4E73EB` 本体（0x4E73EB，`__security_check_cookie` 等价）：
  ```text
  cmp ecx, ds:dword_559A68
  jnz loc_4E73F5
  rep retn
  loc_4E73F5: jmp ___report_gsfailure
  ```
  它只比较 ECX 与全局 cookie；相等则 `rep retn`（没有返回值、不保存栈），不等则 `jmp ___report_gsfailure`。`___report_gsfailure` 是 collapsed 0x4F0F4F。
- cookie 负载：全 1,003 条 `mov eax, …dword_559A68`（952 展开 + 51 collapsed）中，**994 条下一条是 `xor eax,ebp`**，2 条是 `xor eax,esp`（`__local_unwind4` 0x505F60 与 `__local_unwind2` 0x50694C，都是 CRT），其余 7 条是 `___security_init_cookie`、`__SEH_prolog4`、`___report_gsfailure`、`__IsNonwritableInCurrentImage` 等初始化/异常 helper。也就是说：业务 cookie 的口径确实是 `cookie ^ EBP`，但**不是全局唯一形态**；如果翻译 CRT/EH helper，两个 `cookie ^ ESP` 也需处理。
- `___security_init_cookie`（collapsed 0x5044C4）写全局（0x50454C `mov [0x559a68],esi`）；`Concurrency::details::Security::InitializeCookie`（0x4EC84C）与 `SEH_505240`（0x4F12A0/0x4F13B6/0x4F140D）也读写/使用全局。这些是启动/异常基础设施，非业务 cookie 自洽。

#### 1.4.2 对 guest 可见行为的影响（事实）

- 对业务函数，cookie 只以两种方式出现：序言 `mov eax, ds:559A68; xor eax, ebp; mov [ebp-4], eax`，尾声 `mov ecx,[ebp-4]; xor ecx, ebp; call sub_4E73EB`。写入值只放在 `[ebp-4]`（编译器保留槽），比较只在同函数尾声；**未发现** cookie 值作为参数/返回值/全局字段传出（扫描全部引用及相邻指令；`sub_4E73EB` 只接收 `cookie ^ frame` 值并比较）。因此：
  - 用**稳定的每帧 handle H** 替换 EBP：`[frame-4] = cookie ^ H`，尾声 `cookie ^ H` 比较仍相等；业务语义不变（只要 H 在函数生命周期内不变，且所有分配/异常/EH 不改变 H）。这是审计原型 io-control §3.6 用 materialized frame base handle 验证过的方向；**注意**：不能用会在 dynamic alloca 后变化的当前 RSP 作为 H（§1.1 的 alloca 函数也可能有 cookie），要用入口捕获的 stable frame handle/锚点。
  - 若**丢弃** cookie 写/检查：正常控制流不变；只在 guest 栈被破坏/溢出时少了 `___report_gsfailure` 的显式 abort（可能仍会由宿主内存错误/崩溃暴露，但不是同一 guest 行为）。这是行为差异。
  - 若保留 guest EBP 作为 32 位状态：可保留原 cookie 精确值，但与 §1.3 的 no-guest-EBP 冲突。
  - 若只依靠**宿主 stack protector**（`/GS`、`___stack_chk_guard`/`___stack_chk_fail`）：它保护的是宿主 C++ 栈，不替代 guest `0x559A68` 的语义，也不能让 guest 代码的 `call sub_4E73EB` 变成正确行为；两者独立。
  - 全局 cookie 本身是 guest 内存；如果 guest `___security_init_cookie` 被翻译/执行，正常启动后值可能是运行时生成（不一定 0xBB40E64E）。如果绕过它，保持 PE 初始值或任意稳定值都只影响“guest 若主动读全局”的可见值（未发现业务读取）；自洽检查仍成立。
  - 若翻译 `__local_unwind2/4` 这类 CRT helper，`cookie ^ ESP` 的 ESP 也必须替换为稳定 handle（且这里不是 EBP）；若 CRT/EH 走替换，则随替换消失。
- **结论**：从 guest-visible 看，正常业务没有证据依赖 cookie 的具体存储值；唯一可观察差异是栈破坏时的 abort 行为。选 B（稳定 handle + 保留检查）在正常行为与原 abort 路径之间最接近；选 A（丢弃）是简单但显式放弃 guest GS abort。需要产品裁决（本报告不裁决）。

### 1.5 `setjmp` / `longjmp`

- 搜索命令（2026-12-17）：
  - `grep -n 'setjmp\|longjmp' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` → `longjmp` 1 行：`.text:00506016 ; [0000001C BYTES: COLLAPSED FUNCTION _seh_longjmp_unwind4(x). PRESS CTRL-NUMPAD+ TO EXPAND]`；`setjmp` 0 行。`.c` 中两者均 0。
  - `grep -in 'longjmp' AGERC.DLL.lst` → 4 行：`0x10032C76 jmp ___CxxLongjmpUnwind@4`、`0x10033103 jmp __seh_longjmp_unwind4@4`，以及两个 collapsed 定义（`0x100473A0`、`0x1007B7D6`）；`setjmp` 0。
  - `grep -n '506016' AGE.lst` → 只有定义行，无 `call`/`jmp`/`offset` 引用；`grep -n '_seh_longjmp_unwind'` AGE → 仅该定义。
  - 导入表/`__CxxLongjmpUnwind`：AGE 0；AGERC `__CxxLongjmpUnwind` 2 行（thunk/定义），无 `setjmp`。
- **结论**：**未发现（AGE 与 AGERC 均无 `setjmp`；AGE 无业务 `longjmp`）**。AGE 仅有 CRT collapsed 定义 `_seh_longjmp_unwind4` 且无任何引用；AGERC 有 CRT 内部 `__CxxLongjmpUnwind@4`/`_seh_longjmp_unwind4@4` thunk，但无 setjmp，也没有业务 call/取址证据。
- 下界说明：`grep` 是符号/文本级；间接通过寄存器、计算后的目标不可能由这种搜索排除；但没有 IAT 导入、没有 `offset` 取址、没有 call 引用。可表述为“未发现（含下界说明）”，不能写成“绝对不存在”。审计 r4 对 AGERC 写 `longjmp`(4)；本机按大小写不敏感 `grep -in longjmp` 也得 **4** 行（2 thunk + 2 collapsed 定义，均 CRT 内部），按区分大小写 `grep longjmp` 是 2 行——**审计的 4 与“大小写不敏感行数”对齐**；不是业务 `longjmp` 调用。

### 1.6 与现有 AOT 实现/文档对照

- **alloca/probe**：
  - `apps/emulator-lift/src/gen/lift_struct.h` 的 S7 判据（注释 13–16）明确：`sub/add esp,reg`、`and esp,imm`、`mov esp,<非帧reg>`、`pop esp`、`xchg` 碰 ESP ⇒ 该函数不可结构化；注释直接说 `__alloca_probe` 家族就是这样被挡下的（“它自己 `add esp,eax`”，按本节字节重解码实际是 `xchg esp,eax`/对齐探测）。`docs/03-emulator/aot-s7-evaluation.md` §1 给出同一判据。⇒ 现有 AOT **没有 guest alloca 的 lowering**；这些函数走旧的非结构化/派发/Trampoline 机制（旧状态模型保留 guest ESP/EBP）。
  - `docs/03-emulator/aot-alloca-evaluation.md` 的标题是 “AOT 寄存器提升（alloca Cut A）评估”，说的是把 9 个 guest 寄存器槽从 `%st` 提升为函数内 `alloca [9 x i32]` 的 **LLVM alloca**，与 guest `_alloca`/`__alloca_probe` 无关；**不能当作已有全部支持**。
- **fuzzy-sp**：S7 判据中的 `and esp,imm`/`mov esp,<非帧reg>`/`xchg` 会把它列为非结构化；旧 AOT 没有专门 fuzzy-sp 处理（搜 `apps/emulator-lift`/docs 只有审计和 `lift_struct.h` 的阻塞说明），走旧机制。新方案删除旧机制后需要 §1.2 的处理。
- **GS cookie**：
  - 旧 AOT 通过保留 guest EBP/guest 栈帧来让 cookie 自洽；`docs/03-emulator/p2-204/key.md`（0x471189 的 cookie 写入 / 0x559A68）明确“只要不移动现有局部就不受影响”、`sub_4E73EB` 是 `__security_check_cookie`；`apps/emulator-lift/docs/thread-model-feasibility.md:396` 也记 `/GS` 帧由 guest 自己处理，铺帧必须保留 cookie 槽（`cleanup_bytes=4`）。`docs/03-emulator/aot-s7-evaluation.md` 把 `0x4E73EB` 列为一个有 614 个直接 call 上游的 closure 根；旧 AOT 把它当普通 guest 函数翻译。
  - ⇒ 旧机制是“guest 平铺栈 + guest EBP”；新方案没有 guest ESP/EBP，不能直接复用，需要 §1.4 的替代。
- **RTC**：AGE 0；AGERC `/RTC` 是 AGERC 研究的事（审计 §5.1 延后）。旧 AOT 若遇到 AGERC 的 RTC，会需要丢弃/映射；本轮不展开。
- **setjmp/longjmp**：现有 AOT 文档 `docs/03-emulator/aot-function-abi-design.md` 明确“任意 EA resume；setjmp/longjmp/iret/obfuscation/overlay”不支持/是普通 call（在 AOT ABI 设计中不把 longjmp 当正常调用）；AGE 也没有这些点。新方案 §1.9 的“预期不存在、不支持”与事实不矛盾；无需现有支持。
- **`sub_4E73EB` / `fs:0`**：旧 AOT 不删除 guest EH/cookie；新方案 §1.3 说“CB cookie/fs:0/EBP 丢弃或映射”，这是新工作。这里要提醒：`sub_4E73EB` 本身是 guest 函数（旧 closure 根），不是导入；若 new scheme 把它当 shim 也要注意其调用约定（ECX 传入 cookie 值，返回 void），但它是静态代码，不是 Win32 shim。

### 1.7 宿主侧 lowering/options（win x64 与 macOS arm64 同等）

**先分开两类**：

- **Guest 形态（x86/MSVC、PE32）**：`__alloca_probe`/`_16` 的 ESP 改写、`and esp,-16`、`fuzzy-sp` 的 EBX 保存 ESP/retaddr、GS cookie 的 `cookie ^ EBP`、AGERC 的 `__RTC_*`、`fs:0`/SEH、`setjmp` 不存在。这些是**目标代码形状**，不是宿主选择。
- **宿主侧选择**：是否把 host 栈放进 4G arena；alloca 是 host 动态栈分配还是 arena 手动栈；GS cookie 是丢弃还是用稳定 handle；是否保留宿主 stack protector；C++ EH 展开由 host unwinder 承担；各平台的栈界/探测/guard 如何设置。这些**两端都要单独验证**，不能把 win 当唯一。

#### 1.7.1 动态 alloca / stack probe

- 本机实测（`2026-12-17`，`.tmp/redesign-verify/special-stack-forms/host_alloca_probe.cpp` / `host_alloca_only.cpp`；命令见 §3）：
  - `clang++ -O2 -fno-stack-protector -S -target arm64-apple-darwin`：对 `__builtin_alloca` 和大帧均发 `adrp/ldr x16, ___chkstk_darwin` + `blr x16`。
  - `clang++ -O2 -fno-stack-protector -S -target x86_64-pc-windows-msvc`：对同一源发 `callq __chkstk`（随后 `subq %rax,%rsp`）。
  - 默认（不加 `-fno-stack-protector`）Apple Clang 17 还在 `only_alloca` 里插了 `___stack_chk_guard`/`___stack_chk_fail`；x86_64 Windows 目标这个简单函数未插 `__security_cookie`（需要 `/GS`）。这是宿主 stack protector，和 guest `0x559A68` cookie 不同。
- ⇒ **macOS arm64 也要处理 stack probe**（`___chkstk_darwin`），不能照搬“Windows 才有 `__chkstk`”的假设。两者都是 host 编译器按需要发起的 probe；如果 host 栈被放到 4G arena，必须验证这些 helper 在自定义栈上的行为（它可能依赖 OS 的栈界线/guard 页）。
- 选项：
  1. 如果 host 栈在 4G arena：alloca 站点用 host `alloca`/`_alloca`；固定探测可由 host 帧或 host probe；须保留 guest 的 16-byte 对齐、循环累积和 `mov reg,esp` 的 arena handle。Windows 的 `__chkstk` 与 mac 的 `___chkstk_darwin` 都需要 arena 内 guard/栈界实验。
  2. 如果平台实验失败，回到 OS 栈 + 显式物化：动态 alloca 需要 arena 侧平行栈（正是用户要避免的成本）或把 alloca 改成 arena 堆分配 + 显式处理 `mov reg,esp`；这是 fallback 取舍，不是零成本。
  3. 替换 Ogg/Vorbis 与 CRT/ConcRT 函数：可绕开 38 个动态站点，但 Ogg/Vorbis 替换是语义重写（旧 native override 已删除）；CRT 替换也需等价语义。
  4. abort 边界：可机械识别所有 49 点；若首版不支持音频/CRT/ConcRT，在生成期按函数/站点 abort 最直接，但会阻止对应正常功能。
- 对齐：`__alloca_probe_16` 的 16-byte 对齐是 guest 语义；host `alloca` 的默认对齐（x64 Windows 16/Apple arm64 16）需要验证；最好用显式 `alignas(16)`/对齐包装来保证。
- 循环/多 alloca：`sub_4E2130` 的 `0x4E26F3` 在循环内；`sub_4DBAE0` 5 次、`sub_4E2A30` 4 次。host alloca 在循环内也累积；不要错误地合成一个 `alloca`。栈用量上界/guard 需运行期验证。

#### 1.7.2 GS cookie 的宿主侧选项

- **A 丢弃**：删除 guest prologue 的 cookie 存储与尾声 check（或让 `sub_4E73EB` 成为 no-op）。正常控制流不变；丢失 guest stack-corruption abort。全局 cookie 仍可作为数据存在。
- **B 稳定 frame handle**：保留 guest 的 `cookie ^ H` 存储/检查，H 为每个函数入口捕获且生命周期内稳定的 32 位值（可以是 arena 内 frame base handle；**不能是会在 alloca 后变化的当前 RSP**）。`sub_4E73EB` 可以继续是 guest 函数（期望 ECX）或 shim，但只需比较自洽值。宿主 stack protector（Windows `/GS`、mac `___stack_chk_guard`）是另一层，不要把它当作 B。
- **C 显式 guest EBP**：保留 guest 32-bit frame base 寄存器/槽，按原值计算 cookie；与方案“无 guest ESP/EBP”冲突，仅作为例外/回退。
- 宿主侧差异：X64 Windows `/GS` 的宿主 cookie 在宿主 CRT/GS 全局；macOS Apple Clang 默认可能插入 `___stack_chk_guard`（取决于 flags/函数形状）。两者都与 guest `0x559A68` 独立；若 generated C++ 开宿主 stack protector，可能带来额外 abort/性能开销，属于编译选项，不是 guest cookie 的替代。`__builtin_frame_address`/`_AddressOfReturnAddress` 一类获取稳定 H 的办法在优化/内联下不完全可靠（Windows x64 可 `/Oy-` 等；mac 可 `-fno-omit-frame-pointer`），这是实现级取舍 [待核]；更简单是每函数显式建立一个稳定锚（例如入口保存的 handle / 常量）。

#### 1.7.3 EH/异常展开与显式 ESP/EBP 的宿主侧

- 新方案把 guest C++ EH 变成 host C++ 异常；host unwinder 在 win x64（SEH/`.pdata`）和 mac arm64（DWARF `.eh_frame`）不同，但都支持跨 host 函数 throw/catch。**前提是 guest 的 EH 元数据/FuncInfo 已被转换为 host try/catch/RAII**。
- 若翻译 guest 的 EH runtime helper（§1.3.3 的 `_JumpToContinuation`、`__EH_prolog3*`、`_seh_longjmp_unwind4`、`_CallSettingFrame`、`__local_unwind2/4` 等），它们会用 guest ESP/EBP 做栈恢复/上下文；新方案不应让 host C++ 代码去模拟它们，应该把它们作为宿主展开器的替代（或只在“翻译 CRT”的完整方案里个别评估）。这和 §1.3 的“host unwinder”一致，但审计只笼统说“stub/替换”，本报告给出具体 EAs/计数。
- `fuzzy-sp` 的 retaddr 副本/EBP 槽若只用于 guest EBP 链，host 栈帧不需要它；如果某些 guest EH/栈回溯依赖，需要通过 host `__unwind` 信息而不是复制 guest 布局。两个业务函数都没有 EH，所以可直接降；3 个 CRT fuzzy-like 若走 CRT 替换也可以消失。
- 平台实验必须同时覆盖：win x64 的 TEB StackBase/Limit、`__chkstk`、guard；mac arm64 无 TEB，Mach 线程栈/guard，`___chkstk_darwin`；C++ EH 跨 host 回调/shim；多线程/线程栈。**不能说只在 Windows 上做**。

## 2. 仍未核 / 需要运行期或别平台验证的

1. **运行期可达性**：`OggStream`/`OggVorbis` 音频解码簇（`sub_4D9AC0`/`sub_4DA000`/`sub_4E2130` 等）在正常游玩（BGM/AOGG/语音）是否实际执行、分别在哪些音频设置/场景；`sub_484760`/`sub_491060` 等 fixed-probe 函数是否在正常路径（本报告只有直接调用图，未跑产品）。动态 alloca 全部在音频/CRT/ConcRT 的结论是静态的 [已核 静态]，但“具体哪些在正常路径触发”仍 [待核]。
2. **平台实验**：win x64（TEB StackBase/Limit、`__chkstk`/guard、C++ EH/SEH 展开、线程栈/回调）与 macOS arm64（无 TEB；`___chkstk_darwin`、Mach 线程栈/guard、C++ EH/回调）各自验证 host 栈在 4G arena；本报告未运行任何产品/平台实验。当前主机仅 macOS arm64；Windows host 上 MSVC/真实编译器的 codegen 未测（只测了 Apple Clang 交叉 target）。
3. **alloca lowering 的精确契约**：38 个动态站点的 `mov reg,esp` 使用方式、是否只用于缓冲区、是否有其他 `[esp]` 使用；host alloca 的累计/对齐/guard；循环内多 alloca 最坏深度。需要实际实现/运行期。
4. **fuzzy-sp 对齐需求**：`sub_479A80`/`sub_4B0360` 的 16 字节对齐是否被 D3DX/D3D shim 或局部数组依赖；`sub_4B0360` 的 `&arg` 被 `sub_4AAEC0` 怎样读取/保存；需要运行期/逐被调方核对。
5. **GS cookie**：是否保留检查、用何种稳定 H；`___security_init_cookie` 是否执行/全局 cookie 初始值；guest 是否在任何间接路径读取 `[ebp-4]` 或全局 cookie 并作为语义值；需要动态验证。`sub_4E73EB` 作为 guest 函数/shims 的选择会影响 ABI（ECX+void）。
6. **2 个 collapsed 函数 `_memcpy`/`_memcpy_0` 的解码中断**：本次 capstone 线性解码 298/865 字节后停止（剩余可能是数据/跳表）；`raw E8` 已确认其中没有遗漏的 alloca 调用。但 §1.3 的 `and esp`/`mov esp`/`[esp]` 等计数无法保证覆盖这两个函数剩余字节，因此是**下界**。
7. **`longjmp` 下界**：未枚举所有间接 call/计算目标；仅确认无符号/导入/取址文本证据。AGERC 的 4 行是（大小写不敏感）2 个 CRT thunk + 2 个 collapsed 定义（与审计 r4 的 `longjmp`(4) 对齐）；无 `setjmp`，无业务 `longjmp` 调用证据。
8. **`__RTC_*` / AGERC**：AGE 0 已核；AGERC 是延后独立研究（审计 §5.1），本报告未展开其 `/RTC` 语义；`_RTC_CheckStackVars`/`AllocaHelper` 的行数/call 数口径需统一。
9. **与审计的总指令数口径**：本报告解析 `.lst` 得到 `.text` 298,294 条指令样行（过滤了 var 定义/align/db/assume/proc 等；审计写 298,008，差 286 未解）——不影响 EA 级结论，但若要复用本报告的“总指令数”做静态清点，应统一解析脚本口径。
10. **`verification` 结果不包含**：没有构建产品、没有跑 ctest/全量测试、没有启动子代理、没有修改 tracked 文件；所有结论都是静态读取/一次性脚本的读数。

## 3. 复跑命令与读数清单（2026-12-17，macOS arm64）

> 所有脚本在 `.tmp/redesign-verify/special-stack-forms/`；不修改 `corpus/**`、`docs/**`、`apps/**`、`tools/**`。主机 `shasum -a 256` 已核对 PE 一致。

| 命令 | 关键读数 |
|---|---|
| `shasum -a 256 corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` | `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134` |
| `node tools/disasm.mjs --stats` | `.text` 406,227 行 / 0x401000–0x51C600；`.lst` 单调 ✓ |
| `node tools/disasm-fn.mjs summary` | 3,813 函数；21,016 调用点（3,124 解不出目标）；1,805 折叠块 / 175,141 字节；不变量 ✅ |
| `python3 .tmp/redesign-verify/special-stack-forms/scan.py` | `.lst` 展开 299,544 指令样行（其中 `.text` 298,294）；collapsed 解码 60,859 条；`__alloca_probe` 桶 42（子串含 `_16`：10 fixed + 29 `_16` 展开 + 2 wrapper jmp + 1 collapsed fixed；`_16` 桶 38）；raw E8 `49` 且 `extra n=0`；`and esp` 14；`mov esp,非ebp` 21；`mov esp,mem` 16；`xchg esp` 2；`xor reg,ebp` 1,602；`call sub_4E73EB` 1,273；`dword_559A68` 953（+1 数据定义） |
| `python3 .../alloca_detail.py` | 51 个 call/jmp alloca 站点（含 2 wrapper jmp）；被选中的 collapsed 站点上下文（EA/owner/eax 来源）见输出；`_memcpy`/`_memcpy_0` 解码不完整 WARN |
| `python3 .../esp_report.py` | 非标准 ESP/EBP 站点逐条 + `[esp]` 194 / `[esp...]` 1,801；`leave` 383；`mov ebp,other` 19；`pushad/popad` 0 |
| `python3 .../cookie_count.py` | cookie 引用 1,009 指令（953 展开 + 56 collapsed）；`mov eax,559a68` 1,003（994 后随 xor ebp、2 后随 xor esp、7 其他）；`call sub_4E73EB` 1,273（1,144+129）；`xor reg,ebp` 1,602（含 1 `xor ebp,ebp` @0x506E25） |
| `python3 .../graph.py` | 直接 BFS from `_WinMain@16`：755 函数；alloca owner 直接可达 = `sub_401100`/`sub_454A20`/`sub_499290`/`sub_4B06D0`；`sub_4E2130`/`sub_4E2A30` 仅 `off_55908C` 取址；`sub_4E16D0` 仅 `push offset` 回调；fuzzy 两者直接可达（`sub_479A80`/`sub_4B0360`） |
| `node tools/disasm-fn.mjs impact --up 0x4D9AC0 --depth 8 --max 80` | `sub_4D7BA0 → sub_4D8180 → sub_48C950/sub_48CF70 → sub_48CD80/sub_48CE00`（`sub_48CD80` 取址 `data:??_7OggStream@@6B@`） |
| `node tools/disasm-fn.mjs impact --up 0x4E2130 --depth 10 --max 40` | 命中 0 直接节点；根有取址 `data:off_55908C` |
| `... impact --up 0x4E2A30 ...` | 同上；`data:off_55908C` |
| `... impact --up 0x479A80 / 0x4B0360 ...` | 前者深度 7 到 `_WinMain@16`；后者深度 3 到 `_WinMain@16`（`sub_4B06D0`/`sub_4B4040`/`sub_4B4460`） |
| `node tools/disasm-fn.mjs impact --up 0x401100/0x454A20/0x499290/0x4B06D0 ...` | 均能追溯到 `_WinMain@16`（路径见 §1.1.6） |
| `grep -c 'call    sub_4E73EB'`、`grep -c 'call    j___RTC_CheckEsp'` 等 | AGE 1,144 / AGERC 938；`dword_559A68` 954 行（953+1 定义） |
| `grep -in 'setjmp\|longjmp'` 两语料 `.lst` | AGE `setjmp` 0、`longjmp` 1（仅 `_seh_longjmp_unwind4` collapsed 定义）；AGERC `setjmp` 0、`longjmp` 4（2 个 CRT thunk + 2 个 collapsed 定义） |
| `clang++ -O2 -fno-stack-protector -S -target arm64-apple-darwin host_alloca_probe.cpp` | `___chkstk_darwin` 调用；无 host stack protector（去掉了 flag） |
| `clang++ -O2 -fno-stack-protector -S -target x86_64-pc-windows-msvc host_alloca_probe.cpp` | `callq __chkstk; subq %rax,%rsp` |
| 默认 `clang++ -O2 -S -target arm64-apple-darwin host_alloca_only.cpp` | 还出现 `___stack_chk_guard`/`___stack_chk_fail`（宿主 stack protector） |

> 复核命令输出文件：`scan.out`、`esp_report.out`、`graph.out` 与各脚本同目录。

## 4. 边界与未做

- **只读**：未修改任何 tracked 文件（`corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**` 未动；本报告与脚本在 `.tmp` 下）。
- **未做**：未构建产品、未跑 `pnpm test`/`ctest`/全量测试、未 commit、未起子代理、未运行游戏或原型；没有做 win/mac 平台实验；没有展开 AGERC 语义研究（按审计 §5.1 留后续）；没有运行期验证可达性/数值/对齐/栈用量。
- 读过的关键输入：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（§1.3/§1.5/§1.9/§3.1）、`docs/05-redesign/2026-12-17-lift-plan-audit.md`（§2.5/§2.7/§5.2 第 8 项）、审计附件 `review-r3-instructions.md`（alloca/特殊形态/RTC）、`review-r4-calls.md`（C3/E2）、`review-r2-eh-threads.md`（setjmp/GS 旁证）、`prototype/io-control/REPORT.md`（cookie 帧 handle 原型）、现有 AOT `lift_struct.h`/S7 文档/`p2-204`/`thread-model-feasibility`/`audio-feasibility`/`residual-api/3d-gap.md` 等；以及 `.lst`/`.c` 语料。
- 一次性工具：`common.py`（PE 解析 + capstone 5.0.9 decode + `.lst` 解析）、`scan.py`、`alloca_detail.py`、`esp_report.py`、`cookie_count.py`、`graph.py`、`owners.py`、`lst_ctx.py`，以及 `host_alloca_probe.cpp`/`host_alloca_only.cpp`（只做宿主 codegen 小实验，不链接产品）。
- 平台口径已按 lead 的更正处理：本报告不把 win 当主平台；§1.7 同时列出 win x64 与 macOS arm64 的宿主侧差异。实际本机只验证了 macOS arm64 + Apple Clang 交叉编译 Windows target；真实 Windows/MSVC 与两端运行期实验仍 [待核]。
