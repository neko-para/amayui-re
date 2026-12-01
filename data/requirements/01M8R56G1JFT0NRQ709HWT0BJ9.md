# AOT · host fault 自动交系统写 .ips（--user-run；LIFT_HOST_FAULT_CRASH 可覆盖）

- id: REQ-01M8R56G1JFT0NRQ709HWT0BJ9
- type: req
- status: done
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/fault_report.cpp#host-fault-crash-report-sigsegv
- tags: [emulator-lift, aot, diagnostics]

## 一句话

用户正常体验时的 host fault 是随机的、给不出复现步骤；旧 handler 打印后 `std::_Exit(4)`，macOS **不会**写
`.ips`/core，事务后只能靠终端文本。现在 `--user-run` 会自动把 host fault 交回系统：打印与缺省档**逐字相同**
的报告后恢复 `SIG_DFL` 并从 handler return，让原 fault 指令在 default action 下重执行 ⇒ 系统用**原始 fault PC**
写 `~/Library/Logs/DiagnosticReports/emulator-lift-aot-*.ips`（所有线程；可选 core 另开 `ulimit -c`）。

## 判据 / 开关

- `--user-run`（体验锁建立后）⇒ 自动开；`LIFT_HOST_FAULT_CRASH=0` 显式压掉；`=1` 显式开。
- 非 `--user-run` 且未设 env ⇒ 仍 `_Exit(4)`（测试 / 自动化靠 4 与 guest fault 的 3 区分）。
- ⛔ 只改 host fault 分支；guest fault 的 `_Exit(3)` / 映射 / 归因一行不动；Windows 仍 `_Exit(4)`（本单只 POSIX）。
- `.ips` 里的 faulting thread 可用 `node tools/crash-report.mjs list|copy` 摊平 + `atos` 交叉核对；
  残留 `--user-run` 锁用 `node tools/experience.mjs status|clear`。

## 验证

- CTest `fault-report` 191 checks / 0 fail；新 case `host-fault-crash-report-sigsegv` 断言
  `WIFSIGNALED(SIGSEGV)` + `=== host fault` / `host ctx   : POSIX` / `host pc    : 0x` / `crash mode :`。
- 缺省 `lift-fault-report --child-host-av` ⇒ `exit=4`；`LIFT_HOST_FAULT_CRASH=1` ⇒ `exit=139`。
- 真实 `.ips` 已验证 `#0 childFaultHostCrash() fault_report.cpp:77`（原始 fault PC），`atos` 一致。
- `ctest -R 'fault|token'` 5/5；`pnpm test` 202/0；`pnpm verify` 448/0/2。

## 未做

- Windows 的 VEH 分支仍 `_Exit(4)`（没有 SIG_DFL 机制；要另设计）。
- 真实游戏 / `--audio sdl --sound` 长跑未做；`.ips` 验证用测试子进程。
- `--user-run` 的自动开启用进程内开关断言 + `aot_main.cpp` wiring 钉住；没有在 CTest 真建体验锁。
