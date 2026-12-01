# 🐞S3 tools/experience status 的 win32 命令行兜底扫到自己的 powershell ⇒ 用户退出后仍报 ACTIVE

- id: REQ-01M8S6CBMSJBFRY2WPTHMV6C2J
- type: bug
- status: doing
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- repro: tools/lib/experience.mjs#scanProcessesForUserRun
- severity: S3
- tags: [emulator-lift, tooling]

## 一句话

win32 上 `node tools/experience.mjs status` **恒报 ACTIVE**：锁文件不存在时走的"命令行兜底"用
`Get-CimInstance Win32_Process | ? { $_.CommandLine -match '--user-run' }` 扫进程，而**这个 powershell 自己的命令行里就含
`--user-run` 字面量** ⇒ 必然命中自己。用户退出游戏后 `status` 仍说"用户正在体验"。

## 复现（2026-12-02 / win32 / HEAD `cf4153e`）

- `node tools/experience.mjs status` 连跑两次，报的 pid 分别是 `8812` / `32040`（**每次不同**）；
- `Get-Process -Id <该pid>` 查不到、`Get-CimInstance Win32_Process -Filter "Name LIKE '%emulator%'"` 为空、
  `<os temp>\amayui-re-experience.json` 不存在 ⇒ 报出的 pid 是**扫描器每次新建的 powershell 子进程**。
- 用户报障原话："out-user 的 track 不太准确，我退出了还在那没删掉"。

## 归因（已证明）

- `tools/lib/experience.mjs#scanProcessesForUserRun()` 的 win32 分支：spawn `powershell.exe -Command "… -match '--user-run' …"`；
  `Get-CimInstance Win32_Process` 列出**包括该 powershell 自己**的所有进程 ⇒ 自匹配。
- 现有排除只有 `pid === process.pid`（node 自己），**没有排除 spawn 出来的子进程**（`spawnSync` 结果的 `pid`）。
- POSIX 分支（`pgrep -fl -- '--user-run'`）不受影响：pgrep 默认不匹配自己。

## 判据 / 守卫

- unit test（`@env pure`，注入假 `spawn`，不真起进程）：假 spawn 返回 `{ pid: 4321, status: 0, stdout: '4321\n9999\n' }`
  ⇒ 断言结果只含 `9999`（扫描子进程自身的 pid 必须被排除）。**修前必红**（当前实现会保留 4321）。
- 只断言"扫描子进程自身必须被排除"这个不变量，⛔ 不断言"当前命中几个"这类随环境变的数字。

## 影响面 / 未做

- 代码只动 `tools/lib/experience.mjs#scanProcessesForUserRun`（+ 测试）。
- 不改：锁文件判活（`classifyLock` / `pidAlive` / `readLock`）· `guard()` 语义与返回码 · C++ 侧 `src/runtime/experience_lock.h`。
- 未做：`--user-run` 进程的真实命令行文本（win32 分支只取 `ProcessId`，不带 `command`）—— 这会让"命中的是谁"无法从读数判断；
  本次只有"排除子进程"能证明自匹配，⛔ 不顺手改扫描输出格式（要改另开单）。
- 已知残留：若**调用者自己的父 shell 命令行**里含 `--user-run` 字面量（例如 agent 的 echo），仍会保守地报 ACTIVE。
  方向是"宁可多报"（AGENTS §17 的口径），不是本缺陷。
