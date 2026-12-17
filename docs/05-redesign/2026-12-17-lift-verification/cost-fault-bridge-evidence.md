# cost-fault-bridge — 估算本次的读数/命令记录（2026-12-17，macOS arm64）

> 只读评估的辅助证据；不是结论本身。报告在本目录上一级 `cost-fault-bridge.md`。

## 1. 输入报告/工作树

```text
pwd
=> /Users/nekosu/Documents/Projects/amayui-re
git status --porcelain（开始）
=> 空
```

读取：`.tmp/redesign-verify/context.md`、`summary.md`、`seh-bridge.md`（§0/§1.1–1.9/§2）、
`tls-lifecycle.md`（§0/§1.2/§1.4/§1.6）、`rtti-exception.md`（§1.4/§1.5）、
`stack-arena.md`（§0/§1.3/§1.4/§1.5）、`eh-patterns.md`（§1.5）、`fp-rounding.md`（标题/相关）、
`threads.md`（§0/§5.4/§5.5）、`abi-signature.md`（标题/相关）。

`docs/05-redesign/2026-12-17-lift-technical-plan.md` 全文；
`docs/05-redesign/2026-12-17-lift-plan-audit.md` §2.1–§2.4/§5.1–§5.3；
`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/REPORT.md` §0–§9。

## 2. 现有代码/测试行数

```text
cd apps/emulator-lift
wc -l src/core/seh.h src/core/seh.cpp src/core/memory.cpp
=> 196 630 1370
wc -l tests/seh.cpp tests/seh_boundary.cpp tests/seh_second_context.cpp
=> 433 630 189
wc -l src/win32-shim/kernel32_error_tls.cpp src/win32-obj/winmm_context.cpp \
       src/win32-obj/winmm_timers.cpp src/host/audio.cpp
=> 311 366 403 2013
```

## 3. 关键锚点（抽看）

```text
grep -n '把宿主 fault 变成 guest SEH' src/core/seh.h
=> 56
grep -n '=== guest memory fault ===\|void guestFault\|LONG CALLBACK vectoredHandler\|void segvHandler\|void installPlatformFaultHandler' src/core/memory.cpp
=> 712 / 710 / 914 / 1072 / 978,1122

node tools/disasm.mjs --at --ea 0x4539B0 --lines 35
=> 0x4539D6 push offset __TI1?AVSE_Exception@@
=> 0x4539E1 mov ecx, 0CFh；0x4539ED rep movsd（0xCF dwords = 0x33C）
=> 0x4539EF call __CxxThrowException@8

node tools/disasm.mjs --at --ea 0x453830 --lines 45
=> 0x45383C mov ecx, 14h；0x453843 rep movsd（ER 0x50）
=> 0x45384B mov ecx, 0B3h；0x453850 rep movsd（CONTEXT 0x2CC）
=> 合计 0x31C；不写 desc[0x20]

node tools/disasm-fn.mjs callers 0x4538B0
=> sub_429460 call ×1 @0x429460；sub_43E9F0 call ×12 @0x43e9f0
=> 另 1 个函数体内解不出的调用点；.lst 搜索另有 0x413765 等
```

## 4. 从报告引用的事实（未重做 EA 清点）

- `seh-bridge`：translator 忽略 code、复制 ER 0x50 + CONTEXT 0x2CC、抛 `SE_Exception` 828 B；14 个 catch handler/20 个 catch 子句，3 个业务函数；15 个 CONTEXT 偏移（不读 Eip/ContextFlags）；AV 方向/地址来自 ER +0x14/+0x18；ER.ExceptionAddress +0x0C。
- `seh-bridge`：`RaiseException` IAT 4 点（0x47F8A5 静态死分支、0x4E8AB0 C++ throw、0x50567A FP、0x50C5A9 exception_ptr 重抛）；GS/UEF/int3/栈探测路径；SEH4 39 帧/47 record/14 filter/33 cleanup；共享 handler 0x4F1290 不调 translator；4 个 filter 直捕 AV/非法指令、2 个 `__XcptFilter` 捕 FP；`__except1/2` 是 FP helper。
- `tls-lifecycle`：PTD 0x214；+0x80 translator、+0x88/+0x8c 当前异常/context、+0x90 uncaught、+0x94 specs、+0x98 待析构链、+0x20c rethrow；`_threadstartex` 不复制 +0x80；raw 线程初始无 PTD；FLS/TLS 双索引。
- `rtti-exception`：`_InitBadAllocException` 启动无条件、不读 PTD；`_CurrentException` 读 PTD +0x88/+0x90；`exception_ptr` guest 堆 0x54 B，可跨线程。
- `stack-arena`：macOS arm64 同栈子集 30 checks/0 fail；跨手动切换异常 exit 134；guard 访问 SIGBUS；win64 未测；`0x100000000` 基址不可用。
- `threads`：DirectSound 线程 0x4B5FE4（start 0x4B5AA0）正常启动路径；WinMM timeSetEvent 0x4CFB61（fptc 0x4D5E40）条件路径；MF/DShow/ConcRT 分档。
- `eh-patterns`：544 FuncInfo/817 EH 函数/75 try/146 HandlerType；`/EHa`、`catch(...)` 与 host ABI 差异；`exception_ptr` 启动路径。

## 5. 约束遵守

- 只写 `.tmp/redesign-verify/cost-fault-bridge.md` 与 `.tmp/redesign-verify/cost-fault-bridge/evidence.md`。
- 未构建、未跑 ctest/测试、未 commit、未起子代理。
- 未修改任何 tracked 文件；收口 `git status --porcelain` 为空（见下）。
