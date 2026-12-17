# cross-review — 交叉复核报告（2026-12-17）

> 独立交叉复核，不是重做各 slice 的核实。工作树：`/Users/nekosu/Documents/Projects/amayui-re`
> （macOS arm64，`main`，HEAD `75ba08b7`）。只写本文件（以及本文件所在 `.tmp` 目录），
> 未改任何 tracked 文件、未改其它报告、未构建产品、未跑全量测试/ctest、未 commit、未起子代理。
> 本报告的时间：2026-12-17（Asia/Shanghai）；所有“本次读数”均为该日复跑。
>
> **2026-12-17 FP 宽度更正（依据 `fp-width-audit.md`）**：`fistp` 宽度按 PE 字节为 47 对 = **39 qword + 8 dword**（旧转述 OBS 的“fistp qword 6”是按 `.lst` 文本限定符的旧值，仅 6 行带 `qword ptr`）；展开 50 = 39 qword + 11 dword，collapsed 2 = 1 qword + 1 dword，合计 52 = 40 qword + 12 dword；3 个非成对全 dword。宽度以 PE 字节 `DF /7`=qword、`DB /3`=dword 为准；consumer 的 32/8 位读取不能反推宽度。
> 标签：`[已核]` = 本次独立读到/机械复核；`[推断]` = 由已核事实推出；`[待核]` = 本次未核到。
>
> 复核输入：`.tmp/redesign-verify/` 下 stack-arena、seh-bridge、startup-loading、threads、
> abi-signature、special-stack-forms、rtti-exception、eh-patterns、oracle、instruction-census、
> fp-rounding，以及复核过程中出现的 `tls-lifecycle.md`。
> **tls-lifecycle 说明**：我开始时（12:35 左右）`tls-lifecycle/` 下只有脚本/输出、没有 `.md`；
> 复核过程中 `tls-lifecycle.md` 出现，我读取了最终版（357 行）并做了交叉核对（见 §2.11/§1.3/§1.4）。
>
> 本报告的重点不是重抄各报告，而是回答：报告之间是否自洽、数字是否对得上、
> 哪些结论被过度断言、哪些 `[待核]` 被当作已核使用、以及和用户裁决是否冲突。

---

## 0. 结论摘要（先看这个）

| # | 问题 | 结论 / 是否有错 | 关键证据 |
|---|---|---|---|
| 1 | `eh-patterns.md` 的 `__CxxThrowException@8` 全量 **373**（visible 288 + hidden 85；typed 330 + rethrow 43） | **有错：应为 374**。visible 288 不变；hidden 应为 **86**（84 typed + **2 rethrow**）；zero-arg rethrow 43→**44**，控制流 rethrow ≥47→**≥48**。漏掉的是 `COLLAPSED CHUNK` 里 `0x4EFFA1` 的调用。 | `.tmp/redesign-verify/eh-patterns.md:24-25,89-96,236`；反证：`instruction-census.md:122` 自己写 collapsed `_CxxThrowException(x,x)` **86**；`census_raw.json` 计数 288+86；PE 字节 `0x4EFFA1 E8 C8 8A FF FF` → `0x4E8A6E`。见 §1.1。 |
| 2 | `seh-bridge.md` 的 GS cookie 检查 `call.*sub_4E73EB` = **1,145** | **有错：实际 call 站点 1,144**。1,145 的 grep 命中了函数定义行 `; void __thiscall sub_4E73EB(void *this)`（`__thiscall` 含 `call` 子串），不是调用。special-stack 的 1,144 正确。审计的 1,145 应同源。 | `seh-bridge.md:179,291,358`；`special-stack-forms.md:19,341`；命令读数见 §1.2。 |
| 3 | `startup-loading.md` 的 CRT “TLS 单索引（TlsAlloc 结果存 0x55A234）” | **有错/不完整**：CRT 至少 **两个** OS 索引：`0x55A234`（`TlsAlloc`，存 FLS/TLS getter 指针）与 `0x55A230`（`FlsAlloc` 或 TLS fallback，存 PTD）。审计的“TLS 仅 CRT 单索引 `dwTlsIndex`”也不成立（`0x55EF58` 是 ConcRT SchedulerBase 的索引）。 | `startup-loading.md:103,523,640,695-696`；`tls-lifecycle.md:24,200`；`__mtinit` 0x4F0D86 `call [TlsAlloc]`→`mov [0x55A234],eax`，0x4F0E06 `call eax`(FlsAlloc fallback)→`mov [0x55A230],eax`。见 §1.3。 |
| 4 | `rtti-exception.md` 把 `[ptd+0x90]` 标为“当前 context” | **有错（标签错）**：`+0x90` 只被当作零/非零的 uncaught/nesting 计数检查；当前异常 context 指针是 `+0x8c`。`_CurrentException` 在此只读 `+0x88`、`+0x90`，不读 `+0x8c`。 | `rtti-exception.md:253` vs `tls-lifecycle.md:113,115,133`；`0x50C93F cmp [eax+0x90],edi` / `0x50C945 jne`；0x50C929 读 `+0x88`。见 §1.4。 |
| 5 | `tbyte`/`xword` 的总量 | **不完整**：`instruction-census.md` 的 14/9 是 expanded 口径（只含 `tbyte ptr` + `fld tbyte_*`），未算 collapsed 的 **18 条 `fld xword`**；全量是 **32**（fp-rounding 正确）。审计 8/3 更窄。 | `instruction-census.md:18,154,288-289`；`fp-rounding.md:156-159`；本次 census 统计 collapsed `xword` 18 条/11 函数。见 §1.5。 |
| 6 | `__alloca_probe*` 39/22 vs 49/31、`fldcw` 94/16 vs 110/30、`fs:0` 2293/706 vs 2332/722 | **主要是口径差（expanded-only vs +collapsed），不是矛盾**；各报告多数已标注，但引用时容易误读。 | §1.6 表；`instruction-census.md:19,116-121,168-169`。 |
| 7 | `__CxxThrowException` 的 288 vs 374 | **口径差但 `seh-bridge` 缺“visible only”标签**：288 是 `.lst` 可见调用点，全量（含 collapsed）是 374。`seh-bridge` 把它写成“调用点 288 个”，易被当全量。 | `seh-bridge.md:167,189`；`eh-patterns.md:25`；见 §1.1。 |
| 8 | 展开指令总数（298,008 / 298,275 / 298,294 / 299,228 / 359,134 / 359,871） | **口径冲突，不应互相引用**：各报告对 `db`/`assume`/align/数据行/`.text` vs 全段/collapsed 是否含 CHUNK/poly 的解析不同。核心族系计数不受影响。 | §1.7；`tls-lifecycle.md:35` 的 359,871 还把 929 行 `db` 等算作“指令”；`eh-patterns/thrown.out` 的 59,129/358,357 只含 FUNCTION、不含 CHUNK。 |
| 9 | `SetUnhandledExceptionFilter` 审计 4 处 vs seh-bridge 3 处 | **仍未解**，不是报告错：seh-bridge 已主动标出“未复现第 4 处”；本次 `sehsources.py` 也只得到 3 个 IAT 调用点。 | `seh-bridge.md:24,184,306`；`seh-bridge/sehsources.py` 读数；见 §1.8。 |
| 10 | 高影响结论抽检（§2 的 10 项） | **通过，但有边界**：RTTI 足以论证“必须支持”，但直接命中仍 `[待核]`；FP/线程/SEH/启动/栈/ABI/oracle 的主要结论均成立；EH 的唯一实质错误是 #1。 | §2 |
| 11 | 各报告的 `[待核]` 是否被别的报告当已核使用 | **未发现明显的越权使用**；`seh-bridge` 的 `PTD+0x20C` 含义 `[待核]` 已被 `tls-lifecycle` 补到（rethrow/catch 标志）；`rtti` 的 `+0x90` 标签错误不是“待核被当真”，而是已核段落写错。 | §3.9 |
| 12 | 平台同等 / shim 口径 | **各报告总体合规**：没有把 win64 当唯一前提，也没有把 Windows 系统组件当 guest 语义来源；`threads`/`fp`/`seh`/`startup`/`instruction-census`/`tls` 都明确写了两端 shim。 | §3.10 |

---

## 1. 报告间矛盾 / 数字不一致（逐条）

### 1.1 `__CxxThrowException` 全量：373 是漏了 `COLLAPSED CHUNK`（应 374）

**定位**

- `eh-patterns.md:24-25`、`:89-96`、`:210`、`:236`、`:408`：
  - `visible 288 (typed 246 + rethrow 42)`
  - `hidden 85 (typed 84 + rethrow 1)`
  - `total 373 (typed 330 + rethrow 43)`
  - `rethrow 43`（35 `push 0;push 0` + 8 zeroed-reg；hidden 1 在 `0x50C716`）
  - `rethrow 路径 ≥47`
- 反证：`instruction-census.md:122` 在同一天的清点里写 collapsed 的 `_CxxThrowException(x,x)` 为 **86** 条（不是 85）。
- `eh-patterns/thrown.out` 的内部读数：`lst instrs 299228 collapsed decoded 59129 total 358357`；而 `instruction-census` 的清点是 `298275 + 60859 = 359134`。这不是同一个解码范围。

**本次复核**

```text
# 288 可见
grep -c 'call    __CxxThrowException@8' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# => 288

# 全量 census（collapsed 含 FUNCTION + CHUNK）
python3 - <<'PY'
import json
d=json.load(open('.tmp/redesign-verify/instruction-census/census_raw.json'))
calls=[x for x in d['collapsed'] if isinstance(x,dict) and x.get('mnem')=='call' and x.get('ops')=='0x4e8a6e']
print(len(calls), [hex(x['ea']) for x in calls if x.get('kind')=='CHUNK'])
PY
# => 86 ['0x4effa1']

# 0x4EFFA1 的 PE 字节
# .text:004EFFA1  E8 C8 8A FF FF   call __CxxThrowException@8
# .lst:004EFF8F  ; [00000017 BYTES: COLLAPSED CHUNK OF FUNCTION CallUnexpected(...)]
```

- `0x4EFFA1` 的前两条指令是 `0x4EFF97 push 0` / `0x4EFF99 push 0`（census），因此它还是一个 **zero-arg rethrow** 调用点（按 `push 0;push 0` 归类）。故：
  - hidden 应为 `84 typed + 2 rethrow` = 86；
  - zero-arg call 点应为 `35+1 literal` + 8 zeroed-reg = **44**；
  - typed 仍 330（246+84），rethrow 43→44，总数 **374**；
  - 按控制流的 rethrow 路径应为 **44+4 = ≥48**（4 个 `jmp` 共享 call 点不变）。
- **根因**：`eh-patterns/ehscan.py:9` 的 `pat_col` 只匹配 `COLLAPSED FUNCTION`，没有匹配 `COLLAPSED CHUNK`；`thrown.py` 的 `coll` 来自 `ehscan.collapsed`（只含 FUNCTION），所以“全 PE 指令流”实际上漏了 122 个 `COLLAPSED CHUNK` 区间。`CallUnexpected` 的那个 chunk 正好包含漏掉的 call。该报告 `thrown.py` 也过滤了 `.text` 外地址，所以 poly 里的 286 个 thunk 同样不在其中。
- **是否推翻主要结论**：不推翻。审计的 288 仍只是可见口径；全量仍大于 288；hidden 的 86 个仍全部落在 CRT/std/Concurrency 库代码（`CallUnexpected` 是 C++ EH 运行时），没有业务类型。**但数字本身必须改**：`373→374`、`hidden 85→86`、`rethrow 43→44`、`≥47→≥48`。也不要把该报告的“全 PE / 全指令流”写法保留。

### 1.2 GS cookie 检查 1,145 vs 1,144（grep 命中函数定义行）

**定位**

- `seh-bridge.md:179`、`:291`、`:358`：`grep -c 'call.*sub_4E73EB'` = **1145**。
- `special-stack-forms.md:19`、`:341`：独立工具得 **1,144**，并明确记录“审计写 1,145，差 1”。

**本次复核**

```text
S=corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
grep -c 'call.*sub_4E73EB'  $S  # => 1145
grep -c 'call    sub_4E73EB' $S # => 1144
grep -n 'call.*sub_4E73EB' $S | grep -v 'call    sub_4E73EB'
# => 381835:.text:004E73EB ; void __thiscall sub_4E73EB(void *this)
```

- 1,145 的第 1,145 个“命中”是函数定义/注释行；`__thiscall` 里含 `call` 子串。实际 **call 站点 1,144**。
- `special-stack-forms` 的 1,144 正确；`seh-bridge` 与审计的 1,145 应统一改为 1,144（或明确写成“展开 call 1,144 + 函数定义 1 行”）。
- 合并 collapsed 后的 1,273 来自 `special-stack-forms`（+129），本次未重新逐条核对；但与 1,144 的展开口径一致。

### 1.3 CRT 的 TLS 索引不是一个，而是两个（0x55A234 + 0x55A230）

**定位**

- `startup-loading.md:103`：“静态 TLS 只有『通过 Win32 API 的 CRT 单索引』这一条”；
  `:523`：“用单个索引（TlsAlloc 结果存 `0x55A234`）”；
  `:640`：“CRT 用单索引 FLS”；
  `:695-696`：“§2.4『TLS 仅 CRT 单索引 dwTlsIndex』：更准确是 CRT 优先 FLS、失败回退 TLS，且两者都是 Win32 API 层面的单索引”。
- 反证：`tls-lifecycle.md:24,200` 明确指出：**`0x55A234` + `0x55A230` 两个槽**；`0x55EF58`（IDA 名 `dwTlsIndex`）是 ConcRT SchedulerBase 的索引，不是 CRT；审计的“单索引”不成立。

**本次复核**

```text
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4F0CE5 0x17B
# 0x4F0D86 call [0x51D0D0] (TlsAlloc); 0x4F0D8C mov [0x55A234],eax
# 0x4F0E04 call edi; 0x4F0E06 call eax (FlsAlloc/TlsAlloc); 0x4F0E08 mov [0x55A230],eax
```

- `0x55A234` = `TlsAlloc` 返回的索引，供 `___set_flsgetvalue`/`__fls_getvalue` 存取 getter 函数指针（`tls-lifecycle` 的第二个 TLS 槽）。
- `0x55A230` = 正常 `FlsAlloc(callback=0x4F0B48)` 返回的索引（FLS 不可用时才是 `TlsAlloc`），是 **PTD 的索引**；`0x4F0E35` 把新 PTD 写入该槽。
- 结论：`startup-loading` 至少漏了 `0x55A230`；其“单索引”表述与 `tls-lifecycle` 及机器码不符。应改为“CRT 至少两个 OS 索引：TLS getter 槽 + PTD 槽（正常 FLS）”，并把“单索引 per-thread 槽”改为“这两个索引都必须维持每线程语义”。`no PE TLS directory/no fs:2C`、以及必须先提供 FLS/TLS shim 的结论不变。

### 1.4 `rtti-exception` 的 PTD `+0x90` 不是“当前 context”

**定位**

- `rtti-exception.md:253`：“读 `[ptd+0x88]`（当前异常记录）与 `[ptd+0x90]`（当前 context）”。
- 反证：`tls-lifecycle.md:113,115,133`：`+0x88` 当前异常记录，**`+0x8c` 当前异常 context**，`+0x90` 未捕获/嵌套异常计数；`_CurrentException` 读 `+0x88` 和 `+0x90`。

**本次复核**

```text
python3 .tmp/redesign-verify/rtti-exception/dis_ea.py 0x50C912 0x80
# 0x50C929 call __getptd; 0x50C92E cmp [eax+0x88],edi; 0x50C93A call ...
# 0x50C93F cmp [eax+0x90],edi; 0x50C945 jne 0x50CA11
# 0x50C94B call __getptd; 0x50C950 mov eax,[eax+0x88] ... CLR codes
```

- `+0x90` 只被 `cmp` 检查零/非零（`jne` 到提前返回分支），未被解引用为指针；它不是 context。`+0x8c` 才在 `CallCatchBlock`/`FindHandler` 中作为 context 指针保存/恢复（`tls-lifecycle` §1.2.2 的 ptdscan 表）。
- 这对 `rtti-exception` 的主结论（`std::current_exception` 读 PTD、必须在 host 异常切换时同步）**没有推翻**；只是把 `+0x90` 的真实语义改正，并补上 `+0x8c`。
- `rtti-exception.md:20,256,267,359` 的“读 `+0x88`/`+0x90`”本身地址是对的；只有 `+0x90` 的“当前 context”标签错。

### 1.5 `tbyte`/`xword`：instruction-census 的“全部 tbyte 操作数 14/9”漏了 collapsed `xword`

**定位**

- `instruction-census.md:18,154,288-289`：`tbyte` 8/3（仅 `tbyte ptr`），全部 tbyte 操作数 14/9（含 6 条 `fld tbyte_*`）。
- `fp-rounding.md:156-159`：expanded `tbyte` 14 条 + collapsed `xword` 18 条 = **32 条**（全在 CRT；无业务 `sub_*`）；并指出审计 8/3 只是 `tbyte ptr` 展开口径。

**本次复核**

```text
# 在 instruction-census 的 collapsed 数据里：
python3 - <<'PY'
import json
d=json.load(open('.tmp/redesign-verify/instruction-census/census_raw.json'))
xs=[x for x in d['collapsed'] if 'xword' in x.get('ops','')]
print(len(xs), len({x['fn'] for x in xs}))
PY
# => 18 11
# collapsed-dis.tsv: 18 xword，11 函数
```

- 结论：`instruction-census` 的 14/9 不是“全部”，是 expanded 口径；应补“另有 collapsed 18 条 `fld xword`，合计 32”。这不影响它的 x87/SSE/MMX 主结论，也不改变“业务没有 10 字节对象”。

### 1.6 明确定义的口径差（不是错误，但不能混用）

| 指标 | 展开/限定口径 | 全量口径 | 判定 |
|---|---|---|---|
| `__alloca_probe*` | 39/22（审计 `2026-12-17-lift-plan-audit.md:144-145`；`seh-bridge.md:291`） | **49/31**（`special-stack-forms.md:15`；`instruction-census.md:19,169`：38 动态 + 11 固定） | 展开 only vs +collapsed；49/31 正确；审计/seh 的 39 是 `.lst` 可见 |
| `fldcw` | 94/16（审计 `:143`；`instruction-census.md:159`） | 110/30（`fp-rounding.md:12,109`：94/16 + 16/14；`instruction-census` 的构件也合 110/30） | 口径差，无冲突 |
| `fs:0` | 2293/706（审计 `:119`；`startup-loading.md:101`） | 2332/722（`instruction-census.md:116,121`；`tls-lifecycle.md:17,36`） | 口径差，无冲突 |
| `tbyte/xword` | 8/3（audit）→ 14/9（instruction-census expanded） | **32**（fp：14 tbyte + 18 collapsed xword） | 前两个是展开口径；instruction-census 漏了 collapsed xword |
| `__CxxThrowException` | 288（audit、seh-bridge，但 seh 未标 visible-only） | **374**（288 + 86；`instruction-census.md:122` 的 86 与 census 一致） | **不是单纯口径差**：`eh-patterns` 的 373 是漏 CHUNK 的错误；见 §1.1 |
| `RaiseException` IAT | 4（`seh-bridge.md:19,162`） | 4（本次 `sehsources.py`） | 一致；审计/r2 只列 2 处，需更正 |
| `CreateThread` IAT | 4（`threads.md:16,42`；`tls-lifecycle.md:139`） | 4（本次代码/重解码） | 一致（0x40261A / 0x4B5FE4 / 0x4EA437 / 0x4EC7C8） |
| EH 元数据 | 817/544/75/108/146/742（audit `:71-74`；`eh-patterns.md:19`） | 同 | 一致 |
| `nIP=0` | 544/544（audit `:85`；`eh-patterns.md:27,49`） | 同 | 一致 |
| `__catch$` | 20（`eh-patterns.md:26,213`） | 20，全部在 `.data`（本次 grep） | 一致；`.lst` 是 `.data` handler 操作数，不是 `.text` 标签 |
| EH typed catch | 52 handlers/11 types/9 business functions（audit `:73-79`；`eh-patterns.md:20,136-163`） | 同 | 一致 |
| `CreateThread` 与线程函数 | 4 个 CreateThread 调用点 + 2 个 CRT/ConcRT 内部点 | 同 | 一致 |

说明：`fldcw` 的 `110/30` 与 `fs:0` 的 `2332/722` 在 `fp-rounding`/`instruction-census` 的构件里能对上；审计的 94/16、2293/706 是 `.lst` 展开行，引用时必须写口径。`alloca 39/22` 同理。

### 1.7 展开/总指令数：多个数字来自不同 parser，不能互相引用

| 来源 | 数字 | 口径/备注 |
|---|---|---|
| audit `2026-12-17-lift-plan-audit.md:128` | 展开 298,008；collapsed 60,859 | 审计的一次性解析器漏了含 `<...>` 的指令行（instruction-census 已指出） |
| `instruction-census.md:49-56` | `.text` 298,269 + `poly` 6 = **298,275**；collapsed **60,859**；总 **359,134** | 最细口径；1,805 个 COLLAPSED（1,683 FUNCTION + 122 CHUNK）；stop 口径下界 |
| `special-stack-forms.md:433` | `.text` 298,294；全部“指令样行” 299,544；collapsed 60,859 | 其 parser 把一些数据/伪指令行也算入；数字不可与上面直接对比 |
| `tls-lifecycle.md:35` | 359,871（展开 + 1,519 个 `.text` collapsed） | 其 parser 的 `.text` 展开为 299,298（含 929 行 `db` 等数据行）再加 60,573；**不是纯指令数**；`scan.out` 也未打印该总数 |
| `eh-patterns/thrown.out` | `lst instrs 299,228` + `collapsed 59,129` = 358,357 | 只解析 `.text` 行和 1,683 个 FUNCTION（不含 CHUNK），故与报告声称的“全 PE”不一致 |
| `fp-rounding`/`threads` | collapsed 60,573 | 只解码 1,519 个 `.text` 区间；`1,805-1,519=286` 个 `poly` 6 字节 `j_*` thunk 被跳过；60,573+286=60,859（每个 poly thunk 1 条 `jmp`）。`fp` 的 `skipped_outside_text 286` 是 **区间数**，不是字节数/指令数 |

- 结论：**核心族系计数（x87/SSE/MMX/fldcw/fs:0/alloca/EH 等）在口径相同的情况下是一致的**；但“总指令数”没有统一 parser。`instruction-census` 的 298,275 + 60,859 = 359,134 是目前最可复核的组合；`tls-lifecycle` 的 359,871 与 `eh-patterns` 的 358,357 不能拿来做“全量指令”比较。各报告若引用总数，应写明 `.text`/全段、是否含 `db`/伪指令、是否含 CHUNK/poly。
- `60,859` 与 `60,573` 的差 286 不是线性解码差异，而是 **286 个 poly import thunk**（每 thunk 6 字节、1 条 `jmp`）；`threads`/`fp` 只统计 `.text` 区间，`instruction-census`/`special-stack` 统计全部 1,805 个区间。

### 1.8 其它未解 / 次要差异

- **`SetUnhandledExceptionFilter`**：审计 `2026-12-17-lift-plan-audit.md:100` 写 4 处；`seh-bridge.md:24,184,306` 只找到 3 个 IAT 调用点（`0x4F101F/0x4F1522/0x503E03`）；本次 `sehsources.py` 输出同样是 3；`UnhandledExceptionFilter` 2 个。**未复现第 4 处**。这不影响 seh-bridge 的结论，但“4 处”仍是未解数字；需要原审计脚本或按另一种口径复跑。
- **`fnstsw` 函数数**：`fp-rounding.md:19` 记 `fnstsw` 362 + `fstsw` 2 = 364/72 函数；`instruction-census.md:176` 记 `fnstsw` 362/71。指令数 362 一致；函数数差 1（可能包含/不含 `fstsw` 的 2 条与函数归属）。这是次要不一致，不影响结论；若要引用函数数，应统一“是否含 `fstsw`、按哪个 owner 归组”。
- **`__CxxThrowException`**：见 §1.1；`seh-bridge` 的 288 需要加“visible only”或更新为 374。
- **`Special-stack` 的 `grep -c 'call.*sub_4E73EB'`**：它写 1,144，且自己解释了审计 1,145 的差；本次复核支持它。`seh-bridge` 应采用同一正则/排除定义行。

---

## 2. 高影响结论抽检（逐条）

### 2.1 RTTI：Live2D 结论足以支持“必须支持”，但不足说“运行期已命中”

**结论：通过（带一个重要边界）**——静态链 + 仓库已有运行记录足以把 RTTI 从“可选/待核”提升为“正常路径必须支持”；**直接命中 0x4C87EF/0x4C87FD/0x4C8815 仍是 `[待核]`**，不能写成“运行期已观测”。

**本次复跑/读数**

- `node .tmp/redesign-verify/rtti-exception/moc-scan.mjs` → `MOC files 238 with 46 32 D_ pattern 238 total pattern hits 5047`（238/238；5047 处）。
- `0x52EE0C dd offset sub_4C87B0`（`.lst:415247`）；`node tools/disasm-fn.mjs show sub_4C87B0` 的取址证据为 `??_7DDTexture@live2d@@6B@（表项 @0x52ee0c）`。
- `0x4C4393 mov edx,[ecx]` / `0x4C4395 mov eax,[edx+14h]` / `0x4C439A call eax`（draw 循环；ECX 是 `this` 的 `IDrawContext` 元素）— 与报告一致。
- `0x4C87EF call ___RTtypeid`、`0x4C87FD call type_info::operator==`、`0x4C8815 call ___RTDynamicCast` — 可见调用点（`.lst:322627-322639`）。
- `IDrawData` 自身 vtable 0x52EEB8，`+0x14`（0x52EECC） = `__purecall`；DDTexture 是 `IDrawData` 的 Concrete 子类（RTTI BaseClassArray），AND：
  - `grep '??_R1A@?0A@EA@IDrawData@live2d@@'` 只在 DDTexture/IDrawData 相关数组出现；没有第二个子类。
- 运行记录（仓库既有，不是本轮）：`data/requirements/01M79P033W150Z107FZZJ5NX1Q.md:11-13`（TITLE 3 张 PNG + 每帧 `CreateStateBlock` + 声明式 Draw）；`01M735AWXRDZKCDT4124BCFF27.md:9,43`（2026-11-13 用户确认 Live2D 渲染正确）；`01M6H6G7FN5BAAJPPQYQEB2M27.md:7`（TITLE 渲染/用户背书）；`01M6WS9G1EQRZ0EYM21V0DPZVY.md:7`（启动 run 进入 `0x522D=SETL2DMOC`）；`SETL2DMOC.BIN.txt` `i341` 238 / `i345` 322，`TITLE.BIN.txt` 567-568 `i352`/`i34e` — 本次复跑吻合。

**判断**

- `[已核-静态]` 从 `_WinMain` 到 `sub_4C4320` 的路径存在；`DDTexture` 的 vtable+0x14 是 `sub_4C87B0`；`sub_4C87B0` 发三种 RTTI 调用。
- `[已核-数据]` 238/238 `.MOC` 都含 type 70 `DDTexture`；`TITLE` 的 Live2D 渲染是既有运行记录（用户确认）。
- `[推断]` 正常的 Live2D 渲染会走到 `sub_4C4320` 的 draw 循环并至少对一个可见 `IDrawContext` 调用 `IDrawData` vtable+0x14，因此执行 RTTI。该推断的关键前提“实际渲染的是这棵 `Live2DModelD3D` → `sub_4C4320` 路径”是静态唯一候选；仓库记录支持，但**不等于直接断点命中**。
- **是否足以说“必须支持”**：**是**（作为设计合同）。原因：(a) RTTI 调用在 `sub_4C87B0` 中位于 draw 方法体内、每次 draw 必先做 `__RTtypeid`；(b) 238/238 模型都有 DDTexture，且 `DDTexture` 的 +0x14 是唯一写入该槽的 concrete vtable；(c) TITLE Live2D 渲染是实际用户确认的行为。若不支持 RTTI/若 abort，正常 TITLE/ADV 的 Live2D draw 会失败。 
- **不能因此写成**：`0x4C87EF` 已在运行期被观测；也不能把“必须支持”当成已通过运行期验收。报告中应保留“直接命中 [待核]”和“两端验收”。

### 2.2 浮点：PC=64 窗口、47/94 与 `OBS-20261114-14`

**结论：通过（fp-rounding 的纠正成立）**；但方案 §1.7“默认 fenv / 不模拟舍入模式”需要写清边界。

**本次复跑/读数**

- `docs/03-emulator/observations.md:884-905`：OBS 原文“PC 固定成 53 位，此后从不改”；全 `.text` 142/17（`fldcw` 94 + `fnstcw/fstcw` 48）；47 个 `or reg,0C00h` + 47 还原。这些与 expanded `.lst` 一致。
- `fp-rounding/lst-cw.out`：`fldcw=94, fnstcw=48, pairs=47`；`pair-cw.out`：47 对全部 `OK=True`，每对窗口内只有 `fistp`；`or eax,0C00h` 47 条。**47 是 47 个设置站；94 是设置+还原；不是另一组 47**。
- 全量 collapsed：`fldcw` 16/14、`fnstcw` 32/29、`fnsave/frstor/fnclex` 各 2；合计 `fldcw` 110/30；`fnstcw` 80；CW 相关 196/55。`fp-rounding` 的构件与 `instruction-census` 一致。
- PC=64 站点（本次从 `collapsed-dis.tsv` 读到）：
  - `start_11`：0x5061D0 `or dx,0x300`、0x5061D9 `fldcw [esp]`；0x506237 还原。
  - `__trandisp1/2`：0x4F2572 / 0x4F25D9 `fldcw [ebp-0xA2]`（表中 `bx=0x133F`）。
  - 业务调用点：`_ldexp` @ `0x4D925F`（`call _ldexp`）；`__CIfmod` @ `0x430C0F`（`call __CIfmod`）— 本次 `.lst` 复读吻合。
- `OBS` 的“fild qword 0”是展开 only；“fistp qword 6”与 PE 字节不符（那是 `.lst` 只打印 6 行 `qword ptr` 的结果）——PE 字节审计（`fp-width-audit.md`）为 47 对 **39 qword + 8 dword**、展开 50 = **39 qword + 11 dword**；collapsed `__ftol2` 有 1 `fild qword` + 1 `fistp qword`；`tbyte` 32（14 expanded + 18 collapsed xword）。
- `OBS` 的 47 个截断站本身正确；但“全 `.text`/PC 从不改”被 collapsed 的 PC=64 窗口反证（start_11/\_\_trandisp/\_ldexp/\_frexp/\_fabs/\_\_ceil_default/\_\_floor_default）。这说明 OBS 的“PC 固定 53”是 **expanded-only** 陈述。

**与用户裁决的关系**

- 用户已裁决 **x87 80→double 是预期**；这不被 fp-rounding 推翻。
- 47 个 `fistp` 的“向零截断”是 **C++ 整数转换语义**，不是 80 位精度偏好；3 个非成对 `fistp`（0x4E6B3E/0x4E6B94/0x4E6BEB）及 `__ftol2` 的初次取整依赖默认 nearest。`fp-rounding` 的“默认 fenv 只有在明确 47 站点显式截断、3 站点保持 nearest、PC=64 窗口另登记/处理后才相容”成立。
- 建议方案把 §1.7 的“不模拟舍入模式/FP 异常标志”限定为“**不保留 per-thread CW/MXCSR 状态**”，并把 47/3/PC=64 写成显式实现或显式偏差；不要写成“所有舍入/控制字都可忽略”。这是需要写进方案/裁决的措辞，不是推翻用户的 double 裁决。

### 2.3 线程：A/B/C 分档、正常 MPG 不触发 MFSession/ConcRT、DShow Request 条件、当前 AOT 实况

**结论：通过**（分类与代码/数据吻合；所有“运行期是否会命中”的强判断都保留了 [待核] 或条件）。

**本次复跑/读数**

- 正常 MPG 条件：
  - `0x487A8A/0x487A90`：先 `strstr(Str,"WMV")` / `strstr(Str,"MP4")`，`[this+0x43C]` 先清 0，命中才置 1。
  - `0x488E29 mov eax,[this+0x43C]; 0x488E31 jnz loc_488EFD`；=0 走 `CoCreateInstance` DirectShow 分支（0x488E3E..），不调用 `sub_485620`（MFSession）。
  - `SYS4INI.BIN` 的 ALF 条目扩展统计：`.MPG` **171**，`.WMV` 0、`.MP4` 0（`dist/install/SYS4INI.BIN` 21,109 条目）。报告说“171 部影片全 .MPG”成立。`MVS*.MPG`/`MVB001.MPG` 是发行资产。
  - `sub_4237B0` 是 play-movie handler；但 `sub_488DC0` 的 MFSession/PPL 分支只在 WMV/MP4 文件名下。`_TaskCollection` 构造在 `sub_485620`（MFSession ctor）中，首次使用 ConcRT 的线程链见 `threads.md` §5.1；正常 MPG 不进入。
- DShow 异步 pin：`CAsyncOutputPin` vtable +0x10 (0x51D96C) = `sub_402DA0`；当前 AOT `graph.cpp:513,518` 只调 `kAsyncVtblLength (0x20)` / `kAsyncVtblSyncRead (0x1C)`，不调 +0x10。参考 DirectShow 合同是否真的调 `Request` 是 [推断]/[待核]，报告对此有明示。
- 当前 AOT 真/伪线程：
  - 真宿主线程：`winmm_timers.cpp:121 thread_ = std::thread([this]{ threadMain(); });`；`audio.cpp:1621 feeder_thread_ = std::thread(&AudioEngine::feederThreadMain,...)`（mixer `audio.cpp:1362` 仅宿主）。
  - 伪线程：`kernel32_sync.cpp:1204` 起 `shimCreateThread` 只建 `PseudoThread`；音频 start=0x4B5AA0 由 `audio_owned` 接管；否则“不执行 start routine”。与报告一致。
  - DShow 异步工作线程当前不触发（不调 +0x10）；MF/CRT/ConcRT 是伪线程/未实现。 
- 分档：A = DirectSound（正常启动路径）；B = winmm / DShow 异步 pin（条件/shim 契约）；C = MF/CRT/ConcRT/UMS/计时器队列（仅 WMV/MP4 或未证实）。与代码/数据吻合。

**边界**：`threads` 的“正常 MPG 不触发 MFSession/PPL”是静态分支 + 资产检查的 [已核-静态]，不是运行期计数；DShow 参考 `Request`、winmm EOS 是否 arm、真机线程计数仍 [待核]。`threads` 已这样标注。

### 2.4 SEH：per-thread translator、0x42966A、0x47F8A5、RaiseException 4 点

**结论：通过**（四处核心事实均成立；另有 1,145 的 cookie 数字错误，见 §1.2）。

**本次复跑/读数**

- `_set_se_translator` 全 `.lst` 只有 3 行：2 个调用（0x4122CE、0x41389C）+ 1 个定义（0x4E8C80）。`_CallSETranslator`：`0x4E7188 call __getptd; 0x4E718D mov eax,[eax+0x80]`；`_set_se_translator` 实现：`0x4E8C8B mov esi,[eax+0x80]; 0x4E8C99 mov [eax+0x80],ecx`。→ per-thread PTD `+0x80`，与报告一致。
- `0x42966A` 的 SE handler：`0x42976A push offset __TI1?AVCommand_ShowMessage_Exception@@`；`0x429776 call __CxxThrowException@8`。不是 `Draw_ReadBMP_Exception`；报告正确。
- `0x47F8A5`：`sub_47F890` 在 `ebx==0` 时 `push 0; push 0; push 1; push 0xC0000005; call RaiseException`；4 个调用点（`0x480254/0x480D31/0x481A38/0x481A80`）前均有 `cmp [ptr],0 / jz` 或 `cmp [edi],0 / jz` 的非空检查；`cmp [..+4],0` 与 `lea ..+4` 后调用。静态上 null 分支不可达；报告正确。`disasm-fn callers sub_47F890` 只给出 2 个函数/3 条 call（共享 chunk 未被树边覆盖），但 `.lst` 4 条 call 均在；不要把该工具的 3 当总调用数。
- `RaiseException` IAT `0x51D1DC` 的 4 个 `FF 15` 调用点：`0x47F8A5`、`0x4E8AB0`（`_CxxThrowException`）、`0x50567A`（`__raise_exc_ex`）、`0x50C5A9`（`__ExceptionPtr::_RethrowException`）— `sehsources.py` 输出吻合。
- `SetUnhandledExceptionFilter`：3 个（见 §1.8）；审计的 4 未复现。
- `seh-bridge` 的 `__CxxThrowException 288` 只是 visible 口径；全量 374（见 §1.1）。
- `seh-bridge` 的 `PTD+0x20C` 含义 `[待核]`：`tls-lifecycle.md:121` 把它补成 rethrow/catch 状态（`ExFilterRethrow` 写、`CallCatchBlock` 清、`___InternalCxxFrameHandler` 读），可回填；不是误用。

### 2.5 EH：元数据/20 个 `__catch$`/同帧 cleanup+catch/无基类 catch 样本；但 373 错误

**结论：部分通过。** 元数据清点、`__catch$`、同帧 cleanup+catch、无基类/MI 样本均成立；`__CxxThrowException` 总数及 rethrow 计数有错（§1.1）。

**本次复跑/读数**

- `ehmeta.out`/`structure.out`：`FI 544`、nTry>0 75、TryBlockMap 108、HandlerTypes 146、cleanup-only 742 / catchall-only 55 / typed 20；`adjectives {0:125,64:13,9:5,8:3}`；`disp==0:100/146`；`ThrowInfo 35`、`CTA {1:8,2:24,3:3}`、`CT properties {0:63,1:2}`、`(mdisp,pdisp,vdisp)=(0,-1,0)`。
- `grep -c '__catch\$'` = **20**，且 20/20 在 `.data`（`grep -c '^\.data.*__catch\$'` = 20）；无 `.text` 标签行。
- `structure.out` 的 same-frame cleanup+catch 行（0x40AAE0 等）与 `inside-try action` 行（0x50C912/0x50CA1F 等）证明存在同帧 cleanup+catch；报告正确。
- `structure.out`：`handler types that are base CT types: []`、`handler types that are any non-primary CT: []`；65 个 CT 全 `(0,-1,0)`，无 `CT_HasVirtualBase`；基类/MI catch **无样本**，报告正确。
- `__CxxThrowException` 计数：见 §1.1（374 not 373）。
- `eh-patterns` 的 `thrown.out` 以 FUNCTION-only 解码（59,129）却声称“全 PE”；`instruction-census` 的 86 已独立反证。

### 2.6 启动：IAT 是 hint/name RVA、Quit 由 sub_412290 捕获、AGERC→AGE 反向依赖

**结论：通过（三项）；但 CRT TLS 单索引说法错误（§1.3）。**

**本次复跑/读数**

- IAT 初始值：`0x51D1AC` 原始字节 `92 1B 1C 00` = **0x001C1B92**；`pe2.mjs 0x51d1ac` 解析为 `KERNEL32.dll!OutputDebugStringA`。⇒ 文件里 IAT 槽是 hint/name RVA，不是“宿主导入地址”；审计 §2.6 的措辞错误，startup 报告正确。
- Quit：`0x4123B8 push offset __TI1?AVCommand_Exit_Exception@@; 0x4123C4 call __CxxThrowException@8`；`0x413551` 的 `catch(Command_Exit_Exception) // owned by 4122E2`（在 `sub_412290` 内），0x41389A 复位 translator；`_WinMain@16` 在 0x4BB517 `call sub_412290` 之后才进入 try（0x4BB51C，state 4）。⇒ Quit 异常不是 `_WinMain` 的 `catch(...)` 捕获；审计的“Quit 清理是 `_WinMain` catch(...)`”只说对清理段；startup 正确。
- AGERC → AGE：`AGERC.DLL.lst` 0x10034CF0 push `"_GetClassObject@4"`、0x10034CF9 call `GetProcAddress`、0x10034D06 存全局；0x10034E19/0x10034E40 用 `"AGE:reg"`/`"AGE:IAGEService"` 调 `_GetClassObject@4`；AGE 导出表 1 个 `_GetClassObject@4`@0x4B52F0。反向依赖成立。
- IAT 18 DLL/310 函数、8 节、入口 0x4EDBDE、无 TLS 目录、无 `.reloc`/debug dir：`pe2.mjs` 与 startup 报告一致（本次重读部分）。
- **失败项**：startup 的“CRT 单索引”与 §1.3 反证冲突，应改。

### 2.7 栈：alloca 49/31、fuzzy-sp 2+3、E 类两口径

**结论：通过。**

**本次复跑/读数**

- `instruction-census/e-classes.tsv`：`E_probe 39/22`（expanded）→ `49/31`（combined）；`E_seh 2293/706` → `2332/722`；`E_eh 758/576` → `1072/788`。
- `special-stack-forms/scan.py`：raw E8 到 `__alloca_probe` 家族 **49**，extra 0；38 个动态 `_16` + 11 个固定 `__alloca_probe`；2 个 wrapper `jmp` 不计 call；`and esp` 2（`.lst`）+ 12（collapsed）=14，其中 2 个是 `sub_479A80`/`sub_4B0360`，3 个是 `__except1`/`__except2`/`__87except`（fuzzy-sp-like 共 5 个）。 
- `__except1/2/__87except` 序言/`and esp,-16` 在 collapsed 重解码中可见；`sub_479A80`/`sub_4B0360` 的 `.lst` 展开可在 `and esp,0FFFFFFF0h` 处确认。`mov esp,非ebp` 21（2 业务 + 16 `mov esp,[mem]` + 3 `mov esp,ebx`）。报告的数字与代码一致。
- `tbyte` 见 §1.5；`call sub_4E73EB` 见 §1.2。
- 特别说明：`special-stack-forms/scan.py` 把 `alloca_sites.json` 写到仓库根（见 §5 “工作树清理”）；`.tmp/redesign-verify/special-stack-forms/alloca_sites.json` 已有同内容文件。我在复核结束时移除了根目录的重复件，未改报告/原产物。

### 2.8 栈机制：`arena_stack_test` 30 checks / 0 failures

**结论：通过（本机 macOS arm64 可重跑）。**

**本次复跑**

```sh
cd .tmp/redesign-verify/stack-arena
ulimit -c 0; ./arena_stack_test 2>&1 | tail -8
# ... 
# guard page access: sig=10 fault_addr=0x301000000 in_guard=1
# PASS: PROT_NONE guard page faults instead of auto-growing
# partial-stack large frame: sig=10 fault_addr=0x3057dffc0 in_stack=1 below_committed=1
# PASS: partially committed arena stack does NOT auto-grow
# SUMMARY: 30 checks, 0 failures, arena base 0x300000000
```

- 该二进制与源都在 `.tmp/redesign-verify/stack-arena/`；本次只运行，未重建。
- 报告对 win64 的 W1–W12 仍未做；macOS 结果只证明 macOS 同栈子集，不能关闭 win64 栈机制项；报告中已如此标注。`DeallocationStack`/TEB 偏移、`__chkstk`、guard、跨线程等 win64 事项仍 [待核]。

### 2.9 ABI：sub_4CF190 ST0、sub_407540 EDX:EAX、varargs 683、sret 无实例

**结论：通过。**

**本次复跑/读数**

- `0x4CDC56 call sub_4CF190` → 下一条 `0x4CDC5B fstp [ebp+var_8]`；函数体末尾 `0x4CF1B1 call sub_4CF130` 的结果留 ST0；与 `.c` 的 `void` 不符；ST0 double 成立。
- `0x4078C2 mov eax,[esi+0A5090h]`、`0x4078C8 mov edx,[esi+0A5094h]`、尾 `retn`；EDX:EAX 64 位返回成立；`sub_476710` 尾跳到 `sub_407540`；`sub_407540` 的 `@<ebx>/@<edi>` 是保存/临时，不是参数（`xor edi,edi` 在首次读前、`mov ebx,eax` 在 push 之后）。
- varargs：6 个 guest 变参函数调用数 `205+8+6+21+11+1=252`；`_sprintf_s` 365、`wsprintfA` 61、`_printf` 5；合计 **683**。`__return_ptr` 0；本次未确认 sret 实例（报告也标 [待核]）。
- `sub_4CF190`/`sub_407540` 与审计/报告一致；报告关于“.c 签名不可信”的反例充分。

### 2.10 oracle：解释器删除提交、当前无解释器可执行路径、旧 AOT 参考盲区

**结论：通过。**

**本次复跑/读数**

- `git log --oneline --all --diff-filter=D -- 'apps/emulator-lift/src/interp/*'` → `ab86e249 refactor(aot): 批次 4A ...`；`git show --stat ab86e249` 显示 20 files changed、含 `src/interp` 删除（本报告只重读提交头/统计，未重新构建）。
- `ls apps/emulator-lift/src` = `CMakeLists.txt aot core entry gen gui host plugin ui win32-obj win32-shim`，无 `interp`/`session`；`grep add_executable(emulator-lift...)` 无命中；`src/CMakeLists.txt:452` 为 `amayui-cli`、`:528` 为 `amayui`。当前产品臂没有解释器可执行路径。
- 旧 AOT 参考盲区：`AGENTS.md:310`（§12.5）写生成物与解释器共用 `X86` 语义真源；`apps/emulator-lift/README.md:107,144-145` 记录当前 4 条宿主线程（主/音频 feeder/mixer/winmm）；`src/win32-obj/winmm_timers.cpp:121` 是真实 `std::thread`。Oracle 对“审计只实现 dsound”的更正成立。
- `audit`/旧文档 `thread-model-feasibility` 的“只有音频线程”已过时；这是 oracle/threads 的共同正确修正。
- 旧 AOT 的稳定字段/解释器恢复成本仍 [待核]；报告有标注。

### 2.11 `tls-lifecycle.md` 与 seh-bridge/threads/rtti 的一致性

**结论：基本一致；发现 2 处与前序报告的差异（§1.3 的 startup 单索引、§1.4 的 rtti +0x90），其余一致。**

- `tls-lifecycle.md:17,36`：全 `.text`（展开 + collapsed）`fs:` 2,332 条，全为 `fs:0`；无 `fs:2C`/其他偏移；无 PE TLS 目录。与 `instruction-census` 的 2,332/722 一致。
- `tls-lifecycle.md:24,200`：CRT 用 `0x55A234` + `0x55A230` 两个槽，`dwTlsIndex (0x55EF58)` 是 ConcRT SchedulerBase；与 `threads` 的 `SchedulerBase::CurrentContext` 使用 `0x55EF58`（threads §1.1.3/§5.1）一致；与 `startup` 的单索引冲突。
- `tls-lifecycle.md:113,115,133`：PTD `+0x88` 当前记录、`+0x8c` context、`+0x90` uncaught/nesting；与 `rtti-exception` 的 `+0x88/+0x90` 地址一致、`+0x90` 标签不一致；与 `seh-bridge` 的 translator/PTD 结论一致。
- `tls-lifecycle.md:139`：`_set_se_translator` 只有 2 个调用点、worker 无 `+0x80`；与 `seh-bridge` 一致。
- `tls-lifecycle.md:143-148`：`_threadstartex` 只复制 `+0x54/+0x58/+0x04`；与 `seh-bridge` 一致。
- `tls-lifecycle.md:157`：`_CxxThrowException` 不直接读 PTD；与 `rtti` 的“`_CopyException` 不读 PTD”不同路径但一致。
- 当前 AOT：`tls` 说 winmm 有独立 TLS 数组、main/feeder 共享主数组、FLS callback 丢弃、`TlsAlloc` 6/TlsGetValue 9/...；与 `threads` 的“winmm 第二上下文独立 guest 状态”方向一致（threads 未逐项写 TLS 数组）。`startup` 的“单索引”仍错。

---

## 3. 过度断言 / 缺证据 / 口径错误清单（给修正建议）

1. **`eh-patterns.md` 的 `__CxxThrowException` 计数与“全 PE”方法（必须改）**
   - 位置：`eh-patterns.md:24-25,89-96,210,236,408`；脚本 `eh-patterns/ehscan.py:9`、`thrown.py`。
   - 事实：`COLLAPSED CHUNK` 未解码；0x4EFFA1 漏掉；`373→374`、`hidden 85→86`、`rethrow 43→44`、`≥47→≥48`。
   - 建议：把 `ehscan.py` 的 regex 改为 `COLLAPSED (?:FUNCTION|CHUNK)` 并重跑 `thrown.py`/`rethrow_forms.py`；或至少把“全 PE”改成“`.text` + FUNCTION-only collapsed”并保留正确数字。Rethrow 的 hidden 2（`0x50C716` 与 `0x4EFFA1`）要列全。

2. **`seh-bridge.md` 的 cookie 计数（必须改）**
   - 位置：`seh-bridge.md:179,291,358`。
   - 事实：`grep -c 'call.*sub_4E73EB'` 的 1,145 包含 381835 定义行；实际 call 1,144。
   - 建议：改用 `call    sub_4E73EB` 或指令级解析；并注明 expanded 1,144 / +collapsed 1,273（来自 `special-stack-forms`）。

3. **`seh-bridge.md` 的 `__CxxThrowException 288` 缺“visible-only”标签（建议改）**
   - 位置：`seh-bridge.md:167,189`。
   - 事实：288 = `.lst` 可见；全量 374（含 86 collapsed）。
   - 建议：改为“可见 288；全量 374（见 eh-patterns/instruction-census）”或明确“本 slice 只数展开层”。

4. **`rtti-exception.md` 的 `+0x90` 语义（必须改）**
   - 位置：`rtti-exception.md:253`（另 `:20,359` 的地址引用本身可保留）。
   - 事实：`+0x90` 只做零/非零未捕获计数检查；context 是 `+0x8c`。`0x50C93F cmp [eax+0x90],edi` / `0x50C945 jne` 不 dereference。
   - 建议：把 §1.5 的括号标签改为“+0x88 当前异常记录 / +0x90 未捕获计数（零/非零检查）”；如需提 context，写 `+0x8c`。

5. **`startup-loading.md` 的 CRT 单索引（必须改）**
   - 位置：`:103,523,640,695-696`。
   - 事实：`0x55A234`（TlsAlloc getter 槽）和 `0x55A230`（FlsAlloc/Tls fallback PTD 槽）两索引；审计的 `dwTlsIndex` 0x55EF58 是 ConcRT。
   - 建议：改写为“两个 OS 索引 + FLS 正常路径/ TLS fallback”；保留“无 PE TLS 目录、无 fs:2C”的正确结论。

6. **`instruction-census.md` 的 tbyte 14/9（建议改）**
   - 位置：`:18,154,288-289`。
   - 事实：14/9 是 expanded；collapsed 另有 18 条 `fld xword`，总计 32 条/全部 CRT。
   - 建议：补 `collapsed xword 18/11 funcs`，把“全部 tbyte 操作数”改成“expanded 14/9；full 32；详见 fp-rounding”。

7. **`tls-lifecycle.md` 的 359,871（建议改/加注）**
   - 位置：`:35`。
   - 事实：其 `scan.py` 的 `exp` 计数 299,298 包含 929 行 `db` 等数据/伪指令 + 60,573 collapsed；`scan.out` 未打印总数。与 `instruction-census` 的 298,269 + 60,859 不可比。
   - 建议：若保留此数字，写清 parser 口径（包含 `db`/pseudo、仅 `.text`、只 1,519 个区间）；最好不要当“指令数”引用。其 fs/PTD/TLS 结论不受影响。

8. **`eh-patterns/thrown.out` 的 299,228/59,129/358,357**（与 `instruction-census` 的 298,275/60,859/359,134）
   - 这不是同一口径：fns-only 与 `.text`-only；且 `thrown.out` 的 299,228 含 `db`/伪指令。建议 `eh-patterns` 重生成输出并与 `instruction-census` 对齐，或删去“全 PE”的措辞。

9. **`[待核]` 使用情况（结论：没有发现把未核当已核）**
   - `seh-bridge.md:140` 的 `PTD+0x20C` [待核] 已被 `tls-lifecycle.md:121` 补成 rethrow/catch 标志；这是“后续报告补上”而不是越权。
   - `seh-bridge.md:140` 的 `__InternalCxxFrameHandler` PTD 门控、`tls-lifecycle` 的 PTD 扫描都只做了静态下界；`tls` 已注明 69 calls/39 functions、非业务调用者。
   - `rtti-exception` 的 Live2D 直接命中、`fp` 的 PC=64 运行期可见性、`threads` 的 DShow `Request`/winmm arm、`seh` 的硬件 SEH 链路、`eh` 的 host 编译、`startup` 的 AGERC 运行期、`alloca` 运行期、`stack-arena` 的 win64 等仍 [待核]；没有别的报告把它们写成已核。
   - `tls` 的“AOT Fls log”是既有日志（2026-12-15），其报告明确不是本次运行；这一点标注正确。
   - 唯一需要改口径的是 `startup-loading` 的“TLS 单索引”与 `rtti` 的 `+0x90`；它们是 `[已核]` 语句而非 `[待核]` 误用。

10. **平台同等 / shim 口径（结论：合规）**
    - 复核报告中 `threads`、`fp-rounding`、`seh-bridge`、`rtti-exception`、`startup-loading`、`instruction-census`、`special-stack-forms`、`stack-arena`、`tls-lifecycle` 都明确或实际遵循“win x64 与 macOS arm64 同等；所有 guest 可见 Win32 由 shim”。未发现把“无 #if WIN32”当作透传/平台语义相同的写法；`threads.md:480` 明确说明它只是编译事实。
    - `oracle`/`threads`/`startup`/`stack-arena` 都指出方案 §0/审计的“x64/win64 优先”措辞需改；这不是报告的错，而是对审计/方案的待修口径。
    - 没有任何报告建议“Windows 上直接复用系统 DirectShow/MF/winmm/clock 而不做 shim”。`threads` 还把原程序参考环境（Windows 系统组件）与新 lift 实现选项分开；`tls` 也要求两端都自实现 FLS/TLS/异常生命期。
    - `fp-rounding` 的 `IsProcessorFeaturePresent(10)` 建议按 guest 语义由 shim 决定，符合口径。

11. **与用户裁决的冲突（结论：无实质冲突）**
    - **x87→double**：`fp`/`instruction-census`/`oracle` 都把它当已定预期；`fp` 的 47 RC / PC=64 补充是“整数转换截断与 CRT 错误/精度窗口”的实现合同，不是重开“是否保留 80 位”。建议方案把“默认 fenv”限定为“不保留 per-thread CW/MXCSR 状态”，并显式登记 47/3/PC=64；这属于实现合同细化。
    - **真线程**：`threads`/`tls`/`oracle` 均以真线程为前提；没有报告再用“唯一简单线程”。`tls` 指出当前 AOT 仅音频 feeder/mixer+winmm，guest CreateThread 仍伪线程；与用户口径一致（这是现有 AOT 实况，不是新方案目标）。
    - **AGERC 延后**：`seh`/`rtti`/`tls`/`instruction-census` 都按延后处理；`startup` 只做装载层（允许）；`eh` 只确认 AGE 不受 AGERC 元数据影响。没有 AGERC 语义结论被当已核展开。
    - **Quit/SEH**：`seh-bridge`/`startup`/`tls` 一致显示 Quit 是 `sub_412290` 内的 C++ catch，不是 WndProc SEH、不是 `_WinMain` catch 捕获；这与审计/方案“WndProc 特殊退出路径保留”的措辞冲突——应修改方案/审计文字，不是报告冲突。

12. **引用口径 / 小问题**
    - 报告中的“`__alloca_probe*` 39”与“`fs:0` 2293”等，若是展开 only，建议统一加 `(expanded-only)` 后缀，避免与全量 49/2332 混读。
    - `tls-lifecycle` 的 `0x55A234` 表述“第二个 TLS 槽”建议改成“第二个 **OS TLS 索引**（getter 指针槽的索引）”；`0x55A230` 为 PTD 的 FLS/TLS 索引。该细节在 §1.3 已说明。
    - `instruction-census` 的 `fnstsw` 71 与 `fp` 的 72（含 `fstsw`）建议统一“是否含 fstsw”。
    - `seh-bridge` 的 `SetUnhandledExceptionFilter` 4/3 应注明“审计 4 未复现；本次 IAT 3”；不要留成无结论。

---

## 4. 仍需运行期或别的设备验证的项（综合）

### 4.1 RTTI / 异常 / EH
- **直接断点**：在 TITLE/ADV Live2D 场景对 `0x4C87EF`、`0x4C87FD`、`0x4C8815` 做 trace/计数（本轮只有静态+既有渲染记录）。
- **真正的 Live2D draw 参数**：`sub_4C4320` 的 `IDrawContext` 可见标志、`this[12]` 元素实际类型；`ModelContext+0x30` 是否含 DDTexture（模型数据 238/238 已核，运行期仍待）。
- **EH host 实现**：win x64 MSVC/clang-cl 与 macOS arm64 clang 上，生成的 landing pad/cleanup/catch 跨帧/跨 shim 展开；同帧 cleanup+catch、`callCatchBlock` 的 copy/dtor、`std::exception_ptr` 跨线程、`__ExceptionPtr` 启动期对象。
- **EH 剩余模式**：104/146 个 handler 的非 `mov eax,loc;retn` 出口；6 个 try 函数的寄存器状态写入（0x4bc120, 0x483940, 0x4ec964, 0x512454, 0x47c4f0, 0x47ce00）及其常量传播；574 条非立即数状态写。
- **0x47F8A5** 死分支的运行时确认（目前静态非空检查；不要当业务 AV 源）。
- **SEH**：真机/新 host 的硬件 AV → guest x86 CONTEXT → translator → `SE_Exception` → catch/rethrow 全链路；worker translator（应为 NULL）；`SetUnhandledExceptionFilter` 第 4 处；FP 异常 `__raise_exc_ex`。
- **平台**：以上 win x64 与 macOS arm64 各自做；`winmm`/`DShow` 的 `__CxxThrowException` 不能替代新异常运行时的可观测验收。

### 4.2 线程 / TLS / PTD
- DirectSound 线程真机 boot 命中计数（`0x4B5FE4`，start=0x4B5AA0）、winmm EOS `Delay>=50ms` 的真机 arm 率。
- DShow `IAsyncReader::Request`（0x402DA0/0x40261A）在参考环境是否命中；当前 AOT 不触发；新 lift 两端 shim 契约需裁决。
- MF/CRT/ConcRT/UMS：正常 MPG 不触发（静态分支+171 MPG 已核）；按“不支持则响亮 abort”或补真线程；`_TaskCollection` 是否被其它未识别路径使用仍 [待核]。
- TLS/FLS：当前 AOT 的 Fls callback 丢弃（代码/日志已核）；新 shim 若导出 Fls，必须实现每线程 FLS 值与线程退出回调；raw 线程（DShow/DirectSound/winmm）是否懒分配 PTD、winmm 独立 TLS 数组中的 PTD/translator；两端各自验证。
- `PTD+0x04/+0x5c/+0x60/+0x64` 等待定字段语义；`+0x78/+0x7c` 写点未全；`+0x20c` 建议由 `tls` 的 rethrow/catch 结果回填并验证。
- `current_exception` / `exception_ptr` 在 PPL chore 异常路径的实际触发；跨线程转移、rethrow。
- 平台：win x64 与 macOS arm64 都要做（当前 AOT 读数是 win/mac 的混合历史，不能按“win 优先”理解）。

### 4.3 启动 / 装载
- AGERC 真实装载/`DllMain` 反查 `_GetClassObject@4`、资源 `IDI_ICON1`、版本号/`set:RCVersion`、菜单/对话框、`LoadLibrary` 搜索路径、失败码/文案。
- 两处“名字来自引擎数据”的 `LoadLibraryA`/`GetProcAddress`；AGERC 的 18 个地图导出/运行期使用。
- 各系统模块 `LoadLibrary`/`GetProcAddress` 的 guest 语义（KERNEL32 USER32 GDI32 WINMM D3D9 D3DX9 ole32 OLEAUT32 SHLWAPI imagehlp…）。
- 无 PE TLS 目录和无 `fs:2C` 已核；但 TEB 字段、FLS 路径选路（当前 AOT 走 FLS）与每线程值、`ExitProcess`/`doexit` 退出顺序、`GetCommandLineA`/env/argv/代码页；两端都要做。

### 4.4 浮点 / 指令
- 47 个 `fistp` 截断、3 个非成对 `fistp`（0x4E6B3E/0x4E6B94/0x4E6BEB）、`__ftol2` 的 `fistp qword`、`__ftol2_sse` 的 `cvttsd2si`，在真实数值/边界（NaN/越界）上的 x86 不定值合同。
- PC=64 窗口（`start_11`、`__trandisp1/2`、`_ldexp`/`_frexp`/`_fabs`、`__ceil_default`/`__floor_default`）的正常路径可达性与可见数值差异；`IsProcessorFeaturePresent(10)` 的新 shim 返回值（影响 SSE2/x87 路径）。
- win x64 MSVC/clang-cl 的 FMA 收缩、`(int64_t)`/`(int)` 越界/NaN 结果、`/fp:precise`；macOS arm64 的 `-ffp-contract=off`、SSE/MMX intrinsics 不可用（fp 已做部分本机实验）。
- 所有 `__CI*`/`__ftol2*` 的 st0/EFLAGS 契约；一般化 flags 扫描还没做；CRT 数学 helper 替换还是逐条翻译仍需裁决。
- `x87→double` 的偏差登记（用户已确认预期）；47/3/PC=64 的显式合同/偏差要写进方案。

### 4.5 栈 / 栈机制
- 38 个动态 `__alloca_probe_16` 站点的运行期路径（Ogg/Vorbis、CRT/ConcRT）；`sub_4E2130` 等多 alloca 循环；`mov reg,esp` 的 host 表达。
- `fuzzy-sp` 2 业务 + 3 CRT 的 16 字节对齐/EBX 栈参数取址；`&arg` 物化；GS cookie 用稳定 frame handle 还是丢弃；`fs:0`/EH chunk 的丢弃/映射。
- win64 全套 W1–W12（TEB StackBase/StackLimit/DeallocationStack、`__chkstk`、C++ EH/SEH、guard/溢出、线程栈、host 回调、跨 switch）；macOS 的动态 alloca/VLA、长递归、异步回调、调试器/backtrace；两端都要。
- `__alloca_probe` 调用点是否将来有间接/取址（本 PE 直调 49 完整；但仍不要写成普遍不存在）。

### 4.6 ABI / oracle
- sret 实例的全量清点（本轮未确认）；`.c` `__usercall/__userpurge` 的寄存器参数逐函数 liveness；`call reg` 来源细分（2631/167/36/182/12 是审计读数，本报告只复核总数 3028）；vtable/函数指针表的签名来源。
- varargs host lowering（guest 参数块+guest `va_list` vs host `...`）；两端实现验证。
- 旧 AOT 作为次级参考的稳定字段（exit/frames/stop/region/table misses）在 win/mac 两端当前 HEAD 复测；`region` 在 mac 是否稳定；旧解释器恢复成本实际估算；Wine/真机可用性（仓库没有自动化）。
- 报告 `oracle` 建议的“无新 oracle 需求单”应后续补单（本次只读，未改需求树）。

---

## 5. 本次复跑命令与读数（关键摘录）

> 全部命令从 `/Users/nekosu/Documents/Projects/amayui-re` 执行，2026-12-17。没有构建产品/全量测试/commit；只读仓库与 `.tmp` 输出。下面只列本次实际执行的关键命令；其它在 §2 逐项给出。

```text
# RTTI / Live2D
node .tmp/redesign-verify/rtti-exception/moc-scan.mjs
# MOC files 238 with 46 32 D_ pattern 238 total pattern hits 5047
node tools/disasm-fn.mjs show sub_4C87B0   # 取址证据 DDTexture vtable (0x52ee0c)
node tools/disasm.mjs --at --ea 0x4C4393 --lines 12
# mov edx,[ecx]; mov eax,[edx+14h]; push esi; push ebx; call eax
node tools/disasm.mjs --at --ea 0x4C87EF --bytes 5
# E8 9C 5C 02 00
grep -n "jmp     ___CxxFrameHandler3\|___CxxThrowException@8" ...  # 相关截面见 §2
grep -c "i341" dist/views/data/SETL2DMOC.BIN.txt; grep -c "i345" ...
# 238 / 322
node --input-type=module -e "..." # SYS4INI ALF 扩展统计
# MPG 171 WMV 0 MP4 0 entries 21109
node tools/disasm.mjs --at --ea 0x52EE0C --lines 1
# .data:0052EE0C dd offset sub_4C87B0

# FP
sed -n '884,905p' docs/03-emulator/observations.md
tail -20 .tmp/redesign-verify/fp-rounding/lst-cw.out
# totals: pairs=47 fldcw=94 fnstcw=48
head -5 .tmp/redesign-verify/fp-rounding/pair-cw.out
# PAIR ... 47 OK=True
grep -n "^005061d0\|^005061d9\|^004f2572\|^004f25d9" .tmp/redesign-verify/fp-rounding/collapsed-dis.tsv
# 005061d0 or dx,0x300 / 005061d9 fldcw [esp] / 004f2572, 004f25d9 fldcw [ebp-0xA2]
node tools/disasm.mjs --at --ea 0x4D925F --lines 3   # call _ldexp
node tools/disasm.mjs --at --ea 0x430C0F --lines 3   # call __CIfmod
python3 - <<'PY'  # collapsed xword count
...
PY
# xword collapsed 18 funcs 11

# threads
node tools/disasm.mjs --at --ea 0x487A80 --lines 30   # strstr WMV/MP4, [this+0x43C]
node tools/disasm.mjs --at --ea 0x488E24 --lines 12   # [this+0x43C] branch
grep -n "kAsyncVtblLength\|kAsyncVtblSyncRead" apps/emulator-lift/src/win32-obj/dshow/graph.cpp
# graph.cpp:513 /:518
grep -n "std::thread" apps/emulator-lift/src/win32-obj/winmm_timers.cpp apps/emulator-lift/src/host/audio.cpp
# winmm_timers.cpp:121; audio.cpp:1362,1621
sed -n '1200,1265p' apps/emulator-lift/src/win32-shim/kernel32_sync.cpp
# shimCreateThread => PseudoThread / audio_owned
node --input-type=module -e "..." # SYS4INI
# MPG 171 WMV 0 MP4 0

# SEH / EH
python3 .tmp/redesign-verify/seh-bridge/sehsources.py
# RaiseException 4 ['0x47f8a5','0x4e8ab0','0x50567a','0x50c5a9']
# SetUnhandledExceptionFilter 3 ['0x4f101f','0x4f1522','0x503e03']
node tools/disasm.mjs --at --ea 0x42975A --lines 12
# 0x42976A push __TI1?AVCommand_ShowMessage_Exception@@ ... 0x429776 call
node tools/disasm.mjs --at --ea 0x4E7188 --lines 8
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4E7188 24
# 004E7188 call 0x4f0b2e; 004E718D mov eax,[eax+0x80]
node tools/disasm.mjs --at --ea 0x47F890 --lines 30
# null branch 0x47F8A5; callers at .lst 200615/202009/203636/203664
grep -c 'call    __CxxThrowException@8' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# 288
python3 - <<'PY'  # census 86 collapsed calls
...
PY
# collapsed calls 86 -> CHUNK 0x4effa1
grep -c '__catch\$' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# 20
grep -c '^\.data.*__catch\$' ...  # 20
head -30 .tmp/redesign-verify/eh-patterns/structure.out
# same-frame cleanup+catch, handler types that are base CT types: []

# startup / IAT / AGERC
node .tmp/redesign-verify/startup-loading/pe2.mjs corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x51d1ac 0x51d164
# 0x51d1ac => KERNEL32.dll!OutputDebugStringA ...; IAT slots total 310 ...
node tools/disasm.mjs --at --ea 0x51d1ac --bytes 8
# 92 1B 1C 00 A7 1B 1C 00  (0x001C1B92)
node tools/disasm.mjs --at --ea 0x4123B8 --lines 14
# 0x4123C4 call __CxxThrowException; Command_Exit_Exception
node tools/disasm.mjs --at --ea 0x413545 --lines 30
# 0x413551 catch(Command_Exit_Exception) // owned by 4122E2
grep -n "_GetClassObject@4\|AGE:reg\|AGE:IAGEService" corpus/disasm/files/AGERC.DLL.lst | head
# AGERC 0x10034CF0 push name, 0x10034CF9 GetProcAddress, 0x10034E19/0x10034E40 calls
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4F0CE5 0x17B
# 0x4F0D86 call TlsAlloc -> 0x55A234; 0x4F0E06 call eax -> 0x55A230

# stack forms / census
python3 .tmp/redesign-verify/special-stack-forms/scan.py
# raw E8 ... (alloca 49); ... 
cat .tmp/redesign-verify/instruction-census/e-classes.tsv
# E_seh 2293/706 2332/722; E_probe 39/22 49/31; E_eh 758/576 1072/788
python3 - <<'PY'  # and esp 2+12; xword 18
...
PY
grep -c 'call.*sub_4E73EB' ... / grep -c 'call    sub_4E73EB' ...
# 1145 / 1144

# arena stack rerun
cd .tmp/redesign-verify/stack-arena && ulimit -c 0 && ./arena_stack_test
# SUMMARY: 30 checks, 0 failures, arena base 0x300000000

# ABI
node tools/disasm.mjs --at --ea 0x4CDC50 --lines 8
# 0x4CDC56 call sub_4CF190; 0x4CDC5B fstp [ebp+var_8]
node tools/disasm.mjs --at --ea 0x4078BE --lines 8
# 0x4078C2 mov eax,[esi+0A5090h]; 0x4078C8 mov edx,[esi+0A5094h]
for f in sub_408050 sub_4A1C50 sub_4BFD50 sub_4BFDA0 sub_4BFE00 sub_4C8EE0; do grep -cE "call +$f" ...; done
# 205 8 6 21 11 1 = 252
grep -cE 'call +_sprintf_s' ...; grep -cE 'call +wsprintfA' ...; grep -cE 'call +_printf' ...
# 365 / 61 / 5
grep -c '__return_ptr' ... # 0

# oracle
git log --oneline --all --diff-filter=D -- 'apps/emulator-lift/src/interp/*'
# ab86e249 refactor(aot): 批次 4A ...
git show --stat --oneline ab86e249 | head
grep -rn "add_executable(emulator-lift" apps/emulator-lift/CMakeLists.txt apps/emulator-lift/src/CMakeLists.txt
# 无命中
grep -n 'add_executable(amayui' apps/emulator-lift/src/CMakeLists.txt
# 452 amayui-cli / 528 amayui
ls apps/emulator-lift/src
# aot core entry gen gui host plugin ui win32-obj win32-shim (无 interp/session)
```

**工作树清理说明**：复核开始时 `git status --porcelain` 为空；复核中 `special-stack-forms/scan.py` 的重新运行在仓库根写出 `alloca_sites.json`（13,783 字节），与 `.tmp/redesign-verify/special-stack-forms/alloca_sites.json` **逐字节相同**。它在复核结束时仍存在（tls 报告也记录了它）。本次把根目录这个**重复生成物**移除（保留 `.tmp` 中的原产物），没有改任何报告/脚本；之后 `git status --porcelain` 为空。若不算这次清理，本次**只写了 `.tmp/redesign-verify/cross-review.md`**（以及本文件所在 `.tmp` 目录）。

**未做**：未修改任何 tracked 文件/其它报告；未构建产品；未跑 `pnpm test`/`ctest`/全量测试（仅重跑了一个已存在的一次性 harness `arena_stack_test`，任务明确要求抽验）；未 commit；未起子代理；未恢复/构建旧解释器；未在 win64 或真机上运行任何东西。`win x64` 与 `macOS arm64` 仍同等；本报告中的 macOS 运行读数不代表 win64。

**一句话结论**：主要事实链大都成立，但 `eh-patterns` 的 373 漏了 COLLAPSED CHUNK（应 374）、`seh-bridge` 的 cookie 1,145 多算了定义行（应 1,144）、`startup` 的 CRT TLS 单索引不成立（应两索引）、`rtti` 把 `+0x90` 标成 context 不成立；`tls-lifecycle` 已出现并与 seh/threads/rtti 基本一致。其余高影响结论（RTTI 必须支持、FP 47/94+PC=64、线程分档、SEH 4 点、alloca 49/31、栈 30/0、ABI ST0/EDX:EAX/varargs、oracle 退役与盲区）经本次复跑成立，且各报告的平台/shim 口径总体符合用户更正。

---

## 6. post-review（2026-12-17 13:10 追加：修正确认 + SEH4 独立复核）

> 本小节是同一任务的追加只读复核。只写了本文件；没有改任何报告/源码/数据；未构建、未跑全量测试、未 commit、未起子代理。
> 工作树 HEAD `75ba08b7`，`git status --porcelain` 在开始时为空；结束时仍为空（本轮只在 `.tmp` 写本文件，没有再次产生根目录临时文件）。

### 6.1 五个原作者修正：旧说法是否已从报告里消失

先给 grep 结论，再给逐项确认。

| 旧说法（本次复核前） | 当前报告 | 本次 grep/读数 | 判定 |
|---|---|---|---|
| `eh-patterns`：`__CxxThrowException` 总数 **373**、hidden **85**、rethrow **43**、路径 **≥47**；扫描只含 FUNCTION | 总数 **374**、hidden **86**（`hidden_func 85 + hidden_chunk 1`）、rethrow **44**（literal 36 + zeroed-reg 8）、路径 **≥48**；`COLLAPSED FUNCTION` 1,397 个 + `COLLAPSED CHUNK` 122 个都解码；新增 K16 `chunks_eh.py` | `grep -n '373\|hidden 85\|rethrow 43\|≥47' eh-patterns.md` 只命中历史说明：`:92` 的“上一版 373 漏掉 0x4EFFA1”、`:483` 的“373→374”；当前统计处均为 374/86/44/≥48；`thrown.out` 首行/第 2 行也已是 `collapsed decoded 60573 ... total 359801` / `calls ... 374 ... hidden 86 hidden_func 85 hidden_chunk 1` | **已修正**；旧数字只在“上一版为何错”的对照语境中出现，不是当前结论 |
| `seh-bridge`：GS cookie `call.*sub_4E73EB` **1,145** | 展开 call **1,144**；并明确 1,145 是宽松 grep 命中函数定义注释 `; void __thiscall ...`（`__thiscall` 含 `call` 子串） | `grep -n '1145\|1,145' seh-bridge.md` 仅 `:180`、`:288`、`:500` 解释性出现；当前读数为 `grep -c 'call    sub_4E73EB'` = 1,144（本次复读） | **已修正**；旧数字只作差异解释 |
| `startup-loading`：CRT “TLS 单索引（TlsAlloc 结果存 0x55A234）” | **两个 OS 索引**：`0x55A234`（TlsAlloc getter 槽）+ `0x55A230`（FlsAlloc/TLS fallback PTD 槽）；`0x55EF58` 是 ConcRT；`__mtinit` 的 0x4F0D86/0x4F0E06 有字节级解释 | `grep -n '单索引\|单个索引' startup-loading.md` 只剩 `:717-720` 的“审计单索引不成立”的纠正段；`:39`、`:180-184`、`:533-539`、`:662`、`:835-839` 均已是双索引 | **已修正**；旧“单索引”只在“审计说法不成立”的语境 |
| `rtti-exception`：把 `[ptd+0x90]` 标成“当前 context” | `+0x88` 当前异常对象、**`+0x8c` 当前 context**、`+0x90` uncaught/nesting 计数；`+0x90` 必须为 0 的 `cmp/jne` 也写出 | `grep -n '0x90.*当前 context\|+0x90.*context' rtti-exception.md` 无旧的错误标签；`:20`、`:253`、`:256`、`:360` 均为正确标签；`+0x90` 的 `cmp [eax+0x90],edi` 与 `+0x8c` 的 context 说明与 `tls-lifecycle` 一致 | **已修正** |
| `instruction-census`：tbyte 14/9（“全部 tbyte 操作数”） | **三口径**：展开 `tbyte ptr` 8/3、展开全部 tbyte **14/9**、collapsed `fld xword` **18/11**、全量 **32/20**；并写明 1,805 个 COLLAPSED（1,683 FUNCTION + 122 CHUNK）全部进入解码，`60,859 = 59,415 FUNCTION + 1,444 CHUNK` | `grep -n '32/20\|18 条\|1,805\|1,683' instruction-census.md`：`:18`、`:37-38`、`:55-56`、`:155`、`:292` 都有；本次 census 复算 `FUNCTION 59415 + CHUNK 1444 = 60859` | **已修正**；14/9 仍出现但已是 exploded 分量，不是“全量” |

**仍残留的旧数字/标签（不属于上述 5 条修正范围的，也列出）**

1. **`seh-bridge.md:168` / `:190` 仍写“`__CxxThrowException` 调用点 288 个（审计同数）”**，没有 `visible-only` 标签。288 是 `.lst` 可见口径；全量是 **374**（见本报告 §1.1 与 `eh-patterns` 新值）。建议改为“可见 288；全量 374（含 86 collapsed；`eh-patterns` K4/K16）”。
2. **`startup-loading.md:39`、`:106`、`:529`、`:835` 仍写 `fs:` = 2,293**（`grep` on `.lst` 的展开口径）。full（含 collapsed）是 **2,332/722**（`instruction-census.md:116-121`、`tls-lifecycle.md:17,36`）。这不是 5 条修正的旧说法，但若在总结里写“fs 只有 2293”仍会与全量口径冲突；建议加 `(expanded-only)` 或改 2332/722。
3. **`seh-bridge.md:183`、`:288`、`:500` 仍写 `__alloca_probe*` 39**（宽松 `grep -c 'call.*__alloca_probe'` 的展开口径）。full 是 **49/31**（`special-stack-forms`、`instruction-census` E_probe）。这也不是 5 条修正的范围；需加口径标签。
4. **`eh-patterns.md:10` 的指令流总数 359,801**（`.text` 299,228 + FUNCTION 59,129 + CHUNK 1,444；明确不含 poly）与 `instruction-census` 的 **359,134**（298,275 + 60,859；含 286 个 poly thunk、`.text` 解析更窄）仍不同。两者现在都声明了口径；不要把 359,801 当“全 PE 指令总数”，也不要把 359,134 与 `eh-patterns` 的 `.text` 数字混比。`eh-patterns` 仍以自己的 parser 得 `.text` 299,228（比 census 的 `.text` 298,269 多 953），该差异来自展开行里伪指令/数据行；不影响调用/族系结论。
5. **`tls-lifecycle.md:35` 的 359,871** 仍是用包含 `db`/伪指令的 parser 得到；与上面的 359,801、359,134、audit 298,008 均不是同一口径。该报告未改（不在 5 条修正之内）；其 fs/TLS/PTD 结论不受影响。
6. **`SetUnhandledExceptionFilter`：audit 4 vs seh-bridge 3** 仍未解（`seh-bridge.md:25,185,306,457` 已主动记 `[待核]`）；本次 `sehsources.py` 仍只给 3 个 IAT 调用点。
7. **`fnstsw` 函数数** 71（`instruction-census`）vs 72（`fp-rounding`，含 `fstsw`）仍未统一；指令数 362 一致。影响很小。
8. `eh-patterns.md:36` 的 `__SEH_prolog4` **38** 是“prolog 调用数”，没有把 inline 第 39 帧写进自己的统计；它把“39 帧/SEH4 完整复核”交给 `seh-bridge`。这不是矛盾——但读者若只看 `eh-patterns` 会误以为 SEH4 帧只有 38。建议在 `eh-patterns` 的 K16/摘要行加一句“prolog call 38；含 inline 0x505240 的完整帧数见 `seh-bridge` §1.9（39）”。

### 6.2 SEH4 独立复核（本次的关键新发现）

**结论：`seh-bridge` 的 SEH4 修正成立；39 帧、47 条 scope record、38 prolog calls、`__except1/2` 是 FP helper 不是 scope filter、无业务 `sub_*` 自有 SEH4 帧，均有本次独立读数支持。** 同时确认 `eh-patterns` 的 38/36/5/1 是“调用数”，不是完整帧数。

#### 6.2.1 计数与 owner

```text
python3 .tmp/redesign-verify/seh-bridge/seh4scan.py
# __SEH_prolog4 0x4f1230 38
# __SEH_epilog4 0x4f1275 36
# __except1 0x505af0 5
# __except2 0x505bba 1
# handler 0x4F1290 via direct E8 call? 0   (handler 是硬编码 push，不是被 call)

python3 .tmp/redesign-verify/eh-patterns/chunks_eh.py
# __SEH_prolog4 collapsed_func 38
# __SEH_epilog4 chunk 2 + collapsed_func 34
# ___CxxFrameHandler3 chunk 78 + visible 466
# _CxxThrowException chunk 1 (0x4EFFA1) + collapsed_func 85 + visible 288
```

**38 个 `__SEH_prolog4` 调用点 → 38 个不同函数**（本次用 `instruction-census/census_raw.json` 的 `fn` 字段复算；全部是 CRT/STL/ConcRT，**没有** `sub_*`）：

- CRT/异常/stdio：`__ArrayUnwind`、`eh vector destructor/constructor iterator`、`__onexit`、`_setlocale`、`__callthreadstartex`、`___tmainCRTStartup`、`_printf`、`_flsall`、`_fflush`、`_doexit`、`_fclose`、`type_info::_Type_info_dtor`、`___FrameUnwindToState`、`___DestructExceptionObject`、`CallCatchBlock`、`___BuildCatchObjectHelper`、`___BuildCatchObject`、`__initptd`、`_freefls`、`terminate`、`_inconsistency`、`___updatetmbcinfo`、`__setmbcp`、`___updatetlocinfo`、`__mtinitlocknum`、`__write`、`__commit`、`__fcloseall`、`_raise`、`__close`、`__lseeki64`、`___lock_fhandle`。
- RTTI / FP：`___RTtypeid`、`___RTDynamicCast`、`___set_fpsr_sse2`。
- ConcRT：`Concurrency::details::ContextBase::DetachStealers`、`Concurrency::details::WorkQueue::TryToSteal`。
- 以上共 38 个 owner（33 CRT/异常/stdio + 3 RTTI/FP + 2 ConcRT = 38）；无 `sub_*`。

**第 39 帧（inline，不经过 `__SEH_prolog4`）**：

```text
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x505240 60
# 00505240 mov edi,edi
# 00505242 push ebp; 00505243 mov ebp,esp
# 00505245 push -2
# 00505247 push 0x54d420
# 0050524C push 0x4f1290
# 00505251 mov eax,fs:[0]
# 00505257 push eax; 00505258 sub esp,8; ...
# 00505269 lea eax,[ebp-0x10]; 0050526c mov fs:[0],eax
```

- `0x505240` = `__IsNonwritableInCurrentImage`；其 scope table `0x54D420`（`.data` 里有 `GSCookieOffset` header + 1 条 record：`EnclosingLevel=-2`、`Filter=loc_5052CB`、`Handler=loc_5052DE`）。
- `.lst` 中 `GSCookieOffset` 注释 **39 个**（38 个 prolog scope table + 1 个 inline `0x54d420`）；`seh4tables.py` 的 `table count` 也是 39。`seh4tables.py` 输出：38 个 prolog 帧的 records = `31×1 + 6×2 + 1×3 = 46`，加 inline 1 条 = **47**；其中 filter 非零 13+1 = **14**，filter=0 = **33**。与 `seh-bridge.md:290` 一致。
- 因此 `seh-bridge` 的 **39 帧**（38 `__SEH_prolog4` + 1 inline）成立；`eh-patterns` 的 38 是 prolog 调用数，且 `eh-patterns` 本身没有包含该 inline 帧（见 6.1 残留 #8）。

#### 6.2.2 `__SEH_prolog4` 硬编码 handler `0x4F1290`

```text
node tools/disasm.mjs --at --ea 0x4F1230 --bytes 8
# 004f1230 68 90 12 4F 00 64 FF 35  ...  (push 0x4F1290; push fs:[0])
python3 - <<'PY'
# 全 PE 搜索 68 90 12 4f 00
# => 2 处：0x4F1230（__SEH_prolog4）、0x50524C（inline 帧）
PY
```

- `0x4F1230` 起始 `68 90 12 4F 00` = `push 0x4F1290`；`0x50524C` 同一立即数。全 PE 只有这两处，因此这 39 个帧共用同一个 handler `0x4F1290`。
- `0x4F1290` 是 399 字节、`.lst` 名 `SEH_505240`；`_except_handler3/4` 符号仍为 0 不影响“帧存在”。`seh4scan.py` 报“handler 0x4F1290 的 E8 call = 0”是预期：它是通过 `push` 作为参数传入 `__SEH_prolog4`/inline 帧，不是直接 call。

#### 6.2.3 handler `0x4F1290` 与 translator 的交点

```text
python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4F1290 399
# 所有 call:
#   0x4E73EB (cookie check) ×若干
#   0x506032/0x506062/0x506049/0x50607B  (_EH4_* helpers)
#   0x505240 (__IsNonwritableInCurrentImage)
#   dword ptr [0x530390]  (= ___DestructExceptionObject)
# 无 0x4539B0 / 0x4E70FD / 0x4F03C2 的 call（translator / _CallSETranslator / FindHandlerForForeignException）
```

- **`0x4F1290` 不调用 translator**（无直接调用；本次检查了全部 `call` 指令）。translator 的调用方仍是 C++ frame handler 的 `FindHandlerForForeignException`/`_CallSETranslator`（`seh-bridge` §1.3 已核）。
- `0x4F1290` 有明确的 **0xE06D7363** 分支：`0x4F1372 cmp [ecx],0xE06D7363`；若非零且 `[0x530390]!=0`，先 `0x4F1388 call 0x505240`（`__IsNonwritableInCurrentImage`），再 `0x4F139A call dword ptr [0x530390]` = `___DestructExceptionObject`。`0x530390` 在 `.data:530390 off_530390 dd offset ___DestructExceptionObject`。这是 C++ 异常对象的清理钩子；如 translator 抛出 `SE_Exception`（`0xE06D7363`）且其展开路径经过这些 SEH4 frame，`0x4F1290` 的此分支会被执行（`[推断]` 动态路径；`[待核]` 运行期）。
- 结论保持：`_set_se_translator` 与 SEH4 是两套机制；保留/删除 translator 不能替代 SEH4；反过来 SEH4 也不能替代 translator 在 foreign 异常上的工作。

#### 6.2.4 SEH4 的 filter：AV / 非法指令 / FP 确实被捕

- `___RTtypeid` 的 scope table `0x54C920`：filter `loc_4EE4EF`，`cmp eax,0xC0000005; sete`；handler `loc_4EE503`。
- `___RTDynamicCast` 的 scope table `0x54C9A0`：filter `word_4EE8B6`（同一 AV 检查）；handler `loc_4EE8CA`。
- `___set_fpsr_sse2` 的 scope table `0x54D440`：filter `loc_505D65`，同时检查 **`0xC0000005`** 与 **`0xC000001D`**（非法指令）；handler `loc_505D81`。
- inline `__IsNonwritableInCurrentImage`：filter `loc_5052CB`，检查 `0xC0000005`；handler `loc_5052DE`。
- `___tmainCRTStartup` 的 filter `0x4EDBA0`：调用 `0x4FA18A __XcptFilter`；`__XcptFilter` 的 `0x4FA226..` 分支明确处理 FP 码 `0xC000008D/8E/8F/90/91/92/93`（underflow/divide-by-zero/inexact/invalid/overflow/denormal/stack-check 等映射）。
- 因此 `seh-bridge` 举的“SEH4 filter 直接接 AV/非法指令/FP”不是泛泛而谈：至少 `___RTtypeid`/`___RTDynamicCast`/`__set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 捕 AV，`__set_fpsr_sse2` 还捕非法指令，`__XcptFilter` 捕 FP 码。**这些 filter 可能先于 translator 消费异常**；具体动态顺序仍 `[待核]`。

#### 6.2.5 `__except1` / `__except2` 不是 scope filter

- 5 个 `__except1` 调用点：`0x4EEE2F`（`_frexp`）、`0x4F171B`（`__modf_default`）、`0x4FA17E`（`__ceil_default`）、`0x502E2C`（`__floor_default`）、`0x51117B`（`_fabs`）。
- 1 个 `__except2` 调用点：`0x4EEBE5`（`_ldexp`）。
- 本次读 `__except1`/`__except2` 本体：分别调用 `0x505755`（`__handle_exc`）与 `0x505456`（`__raise_exc_ex`），没有 `fs:[0]`、没有 `__SEH_prolog4`，不是 scope filter，也不产生 SEH4 帧。它们是 CRT 浮点数学错误 helper 的调用目标；`5/1` 是“对 `__except1/2` 的 call 数”，不是 5/1 个 SEH4 filter。
- `__SEH_prolog4` 的 38 个调用点全部在 collapsed FUNCTION；`__SEH_epilog4` 36 中 34 个在 FUNCTION、2 个在 CHUNK（`0x4E9B6F` `_setlocale`、`0x4F3EBC` `__setmbcp`）——与 `seh-bridge.md:289` 一致；缺 epilog 的 2 个函数 `__callthreadstartex`、`_inconsistency` 未本次单独验证，报告已标注。

#### 6.2.6 `___tmainCRTStartup` 的 SEH4 帧包住 `_WinMain`

- `0x4EDA71` `___tmainCRTStartup` 的 prolog `0x4EDA78`（`__SEH_prolog4` 调用，scope table `0x54C858`）；epilog `0x4EDBD8`；`_WinMain` 调用 `0x4EDB86` 落在两者之间。`0x54C858` 的 1 条 record：`Enclosing=-2`、`Filter=loc_4EDBA0`、`Handler=loc_4EDBB4`。⇒ 帧确实包住 `_WinMain` 调用。
- 该 filter 调 `__XcptFilter`（FP/signal），因此顶层启动/`_WinMain` 异常出口不是“纯无 SEH”；但正常 Quit 仍走 `PostQuitMessage`/主循环 C++ catch，不经过它（Quit 结论不变）。

#### 6.2.7 是否有业务 `sub_*` 拥有 SEH4 帧

- **没有**：38 个 `__SEH_prolog4` 调用的 owner 全是 CRT/STL/ConcRT（见 6.2.1 列表）；第 39 个 inline 帧 owner 是 `__IsNonwritableInCurrentImage`。本次枚举的 39 个帧 **没有**业务 `sub_*` 作为 owner。
- 但业务函数会调用这些带 SEH4 帧的 CRT/运行时函数：`_printf`（`sub_4C11C0` 的 `0x4C1225`）、`_setlocale`（`sub_430940` 的 `0x430962`）、`_fflush`（`sub_4BCDC0` 的 `0x4BCE2C`）、`___RTtypeid`/`___RTDynamicCast`（`sub_4C87B0` 的 `0x4C87EF`/`0x4C8815`）、`_ldexp`（`sub_4D9230` 的 `0x4D925F`）等。⇒ “无业务自有帧”不等于“正常/错误路径碰不到 SEH4”；是否能到达仍是 `[待核]`，尤其 `___RTtypeid`/`___RTDynamicCast` 在 Live2D 正常 draw 路径的静态链（本报告 §2.1）已经存在。
- 本次结论是“按可见的 38 个 prolog call + 1 个 inline 枚举”；未排除未知 handler 形式/其它模块（AGERC 未展开），故“无业务自有 SEH4”是**枚举下界内的否定**，不是全局绝对不存在。

#### 6.2.8 审计 §2.3 的“AGE 无 `__try/__except`/`__finally`”被推翻

- **名称口径仍真**：`_except_handler3/4` 名称 0、`; __try` 0、`; __finally` 0、`__CxxFrameHandler3` 之外的 `__try` 注解 0；这解释了为什么之前只看 `.lst` 名称会得出“无 SEH”。
- **帧口径为假**：实际有 39 个 SEH4 帧（38 `__SEH_prolog4` + 1 inline），14 条有 filter 的 record（14 条 `__except` 形状）+ 33 条 filter=0（`__finally`/cleanup 形状），共享 handler `0x4F1290`；47 条 record。`_EH4_*` helper 不是死代码。
- **审计 §2.1/§2.2/§2.3 的对应句子应改成**：“`_except_handler3/4` 名称 0；但 CRT/STL/ConcRT 有 39 个 SEH4 帧（14 filtered + 33 filter=0），全部在 CRT/STL/ConcRT；无业务 `sub_*` 自有 SEH4 帧；`___tmainCRTStartup` 的 SEH4 帧包住 `_WinMain`。” 审计原文 `docs/05-redesign/2026-12-17-lift-plan-audit.md:65`、`:101` 与此冲突。

### 6.3 这条 SEH4 发现对方案 §1.6 / “非 C++ SEH abort 边界”的影响（只陈述，不裁决）

**事实**

1. 方案 §1.6（`2026-12-17-lift-technical-plan.md:78`）写“**非 C++ 的 SEH/硬件异常**不属于 C++ 标准语义：除 WndProc 的特殊退出路径（Quit 路径）保留支持外，其余触发即 crash”。这条把“SEH/硬件异常”当作与 C++ EH 分离、且除 WndProc 外基本不存在的边界。
2. 但目标有 **39 个 SEH4 帧**，其中：
   - `___tmainCRTStartup` 的帧在每次启动的 `_WinMain` 调用外围，filter 调 `__XcptFilter`（FP/signal）；
   - `___RTtypeid`、`___RTDynamicCast`、`___set_fpsr_sse2`、`__IsNonwritableInCurrentImage` 的 filter 直接捕 AV/非法指令；
   - C++ EH 运行时自身也带 SEH4 帧：`CallCatchBlock`、`___FrameUnwindToState`、`___DestructExceptionObject`、`___BuildCatchObject*`、`__ArrayUnwind` 等；它们的 `__finally`/cleanup 和 0xE06D7363 清理路径是实际代码，不是“符号不存在”。
   - 这些帧的 owner 都不是业务 `sub_*`，但业务函数会调用它们（6.2.7）；因此正常/错误路径可以经过 SEH4，尤其 RTTI 路径（Live2D 正常路径静态可达）和文件/stdio/locale/FP 路径。
3. `_set_se_translator` 是独立的一套：translator 由 C++ frame handler 的 foreign 分支调用，`0x4F1290` 不调用它；SEH4 filter 可以直接先接走 AV/非法指令/FP。反过来，translator 抛 `SE_Exception` (`0xE06D7363`) 时，展开路径上若有 SEH4 帧，`0x4F1290` 的 0xE06D7363 分支/清理会执行（动态路径 `[推断]/[待核]`）。
4. `___tmainCRTStartup` 的帧包住 `_WinMain`；Quit 的正常退出仍不经过该 filter（Quit 结论不变）。

**对方案的含意（事实/选项，不裁决）**

- **“非 C++ SEH/硬件异常 abort”不能继续写成“除 WndProc 外基本不存在”**。至少要分三层：
  1. **guest C++ EH（`FuncInfo`/TryBlockMap/HandlerType）**：数量 817/544/75/108/146/742 不变；可由宿主 C++ EH 映射/替代（原方案 §1.6）。
  2. **CRT/STL/ConcRT 的 SEH4 帧（39）**：包含 33 条 cleanup 和 14 条 filter；不是业务自有，但被业务调用链复用。方案必须明确：翻译这些帧（把 `__SEH_prolog4`/`__SEH_epilog4`、scope table、filter/handler 映射到 host 展开/清理）？还是把相关 CRT 函数整体替换（host 等价实现并保留 filter/cleanup 可观察行为）？还是按 abort/显式行为差异处理？三种都会影响错误/异常路径与部分正常清理路径。
  3. **`_set_se_translator`/translator 桥**：仍是 §5.2 的独立待裁决项；SEH4 不替代它，它也不要求“没有 SEH4”。worker 无 translator 的结论不变（见 §2.4/`tls-lifecycle`）。
- **如果方案坚持 abort**：需登记具体的可观察差异，至少包括：
  - RTTI 函数内 AV/非法指令（`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`）会被目标 SEH4 filter 接走，新方案若 abort 则行为不同；
  - `___tmainCRTStartup`/`___WinMain` 顶层 FP/signal filter 行为不复现；
  - C++ EH 运行时的 SEH4 cleanup/`0xE06D7363` 清理（`___DestructExceptionObject` 等）可能不被执行，若这些 CRT 函数仍被翻译；
  - `__IsNonwritableInCurrentImage` 的 AV filter 与 `0x4F1290` 的 0xE06D7363 清理路径；
  - 相关 CRT 函数被业务调用（`_printf`/`_setlocale`/`_fflush`/`_ldexp`/RTTI），不是只在启动/退出路径。
- **如果方案用 host 运行时替换 CRT/EH 运行时**：需要证明/登记 host 等价物覆盖上述可观察行为（catch 对象构造/析构、unwind、异常对象生命周期、filter 的 AV/FP 语义）；不能只把 `_except_handler4` 名称 0 当没有帧。
- **不改变**：
  - C++ EH 元数据计数（817/544/75/108/146/742）与 544 个 FuncInfo/75 个 try 函数等结论；SEH4 是另一套 frame 机制，不等于 `FuncInfo`/`__CxxFrameHandler3`。
  - Quit = WndProc `PostQuitMessage` + 主循环 `Command_Exit_Exception` 的 C++ catch；Quit 不是 SEH，正常退出不经过 `0x4EDBA0` filter。
  - 用户已定真线程、x87→double、AGERC 延后；本发现不改变这些，也不要求重开它们。
- **平台/shim**：SEH4 的 `fs:[0]`/scope table/filter/handler 是 **guest x86 形态**；win x64 与 macOS arm64 两端都需要翻译或替换/映射，不能拿 Windows 系统 SEH/TEB 直接当 guest 语义；macOS arm64 无 SEH 更需要自实现/替换。这一点与用户 2026-12-17 的 shim 口径一致。
- **审计/方案文字建议**：
  - 审计 §2.3`docs/...:65,101` 改为“名称 0，但存在 39 个 SEH4 帧（38 prolog call + 1 inline），handler 0x4F1290；14 filter/33 cleanup；全部 CRT/STL/ConcRT；无业务 sub_* 自有；___tmainCRTStartup 帧包住 _WinMain”。
  - 方案 §1.6 的“非 C++ SEH/硬件异常，除 WndProc 外触发即 crash”改为分层的 SEH4/ translator 边界，至少在 §3.2 的 abort 形态清单里加入这 39 帧的处置；是否保留、替换、翻译、abort 由用户/方案裁决。

### 6.4 更新后的剩余不一致 / 仍 `[待核]` 清单（post-review）

**剩余不一致（均非上述 5 条修正的回归；多为口径或未跟进）**

1. `seh-bridge.md:168,190` 的 **288**（`__CxxThrowException`）仍是可见口径、未加标签；全量 374（`eh-patterns` K4/K16）。建议补“visible only”。
2. `seh-bridge.md:183,288,500` 的 **39**（`__alloca_probe*`）仍是展开口径；全量 49/31（`special-stack-forms`/`instruction-census`）。
3. `startup-loading.md:39,106,529,835` 的 **fs 2,293** 仍是展开口径；全量 2,332/722（`instruction-census`/`tls-lifecycle`）。
4. 总指令数：`eh-patterns` 359,801（`.text` 299,228 + FUNCTION 59,129 + CHUNK 1,444；不含 poly）vs `instruction-census` 359,134（298,275 + 60,859；含 286 poly）；`tls-lifecycle` 359,871（含 929 `db` 等）；audit 298,008；`eh-patterns` 的 299,228 与 census 298,269 仍差 953（parser 对 `.lst` 伪指令/数据行的处理）。**不要拿其中任意一个当“全量指令数”**；核心族系计数一致。
5. `SetUnhandledExceptionFilter` 4（audit）vs 3（`seh-bridge`/本次 `sehsources.py`）仍未解；`seh-bridge` 已把它列为 `[待核]`。
6. `fnstsw` 71 vs 72（含 `fstsw`）函数数差 1，指令数 362 一致；影响很小。
7. `eh-patterns` 的 38 是 prolog call 数；它未包含 inline 1 帧/39 帧（完整帧数在 `seh-bridge`）。建议交叉引用。

**仍 `[待核]`（SEH4 新增/相关；综合）**

- SEH4 帧在实际正常游玩中的执行频率：`___tmainCRTStartup`、`__callthreadstartex`、`CallCatchBlock`/`___FrameUnwindToState` 等是否在正常/错误路径执行；RTTI/FP/stdio/locale 帧的实际触发。
- SEH4 filter 与 translator 的动态先后关系：在 `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 制造 AV/非法指令，观察 filter 是否先接走、translator 是否被调用；`0x4F1290` 的 0xE06D7363 清理路径是否在 translator 抛出时实际执行（`[已核]` handler 分支，`[待核]` 动态）。
- `___tmainCRTStartup` 的 SEH4 帧在 `_WinMain`/启动/退出期间的状态与 filter `__XcptFilter` 的实际行为（FP/signal）。
- `__except1/2` 的 5/1 个调用点（`_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`）在正常 FP 控制字下的触发（它们不是 filter；其 FP 错误路径是否可达）。
- 39 帧之外的未知 SEH4/其它 handler 形式（本次枚举是可见证据的下界）；AGERC 自己的 SEH（`__except_handler4`）仍按审计 §5.1 延后（`seh-bridge` 未展开 AGERC 语义）。
- 业务调用链进入 SEH4 的运行期：`_printf`/`_setlocale`/`_fflush`/`_ldexp`/RTTI 等调用点在正常游戏场景的覆盖。
- 之前的 `[待核]` 未变：Live2D RTTI 直接命中、PC=64 运行期可见性、DShow Request/winmm arm、硬件 SEH→translator 全链路、worker translator、host C++ EH 在两端、win64 栈矩阵 W1–W12、sret 实例、旧 AOT 当前稳定字段等。

**工作树**：本轮只追加本报告；`git status --porcelain` 为空；没有新增根目录临时文件。没有重跑 `arena_stack_test`（本轮未改栈机制；上轮已复跑 30/0）。
