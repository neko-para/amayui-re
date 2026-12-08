# 🐞S2 缺游戏目录时第一次文件调用 shimAbort（无可见提示、非 exit 2）

- id: REQ-01M8S8T6FHX1Y0GRP1DD8SP3J8
- type: bug
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/gui_config.cpp#missing-game-dir-before-gpu
- repro: apps/emulator-lift/src/win32-shim/kernel32_file.cpp#requireVfs
- severity: S2
- tags: [emulator-lift, release, cli]

## 一句话

分发包在玩家机器上**没有游戏目录**时（`--game-dir` 未给、env 也没有、硬编码探测失败），第一次文件调用就走
`kernel32_file.cpp:747-748` 的 `requireVfs()` ⇒ `shimAbort(...)`：**进程 abort，不是 exit 2，且消息只在 stderr**
（win 双击 / mac Finder 双击时玩家看不到 stderr）⇒ 玩家只看到"闪退"。

## 复现（win32，2026-12-02）

- `apps/emulator-lift/src/entry/main.cpp:1177-1182`：`--game-dir` 空 ⇒ `AMAYUI_GAME_DIR` ⇒ `AMAYUI_INSTALL` ⇒ 探测硬编码
  `E:\Games\Eushully\天結`（`fileExists(... + "\\AGE.EXE")`）。
- `apps/emulator-lift/src/win32-shim/kernel32_file.cpp:744-748`：`if (!cpu.vfs->ready()) shimAbort(... "VFS 没有根（--game-dir 未设置）")`。
- 触发点：`docs/03-emulator/release-packaging.md` §1 #1 —— 玩家机上 `game_dir` 为空 ⇒ 第一次 `CreateFileA` 即 abort。
- 判据：在**没有** `E:\Games\Eushully\天結` 的机器上（或临时改掉该路径）双击/直接跑 ⇒ 进程异常终止且没有任何可见提示。

## 修法（2026-12-03 已实施）

- 落点：GUI 的 `require_game_dir`（`src/aot/aot_app.cpp`，GPU bring-up 之前）：空/不是目录/不含 `AGE.EXE` ⇒ exit 2 + 一行指路，不再走到 `shimAbort`。CLI 按父级裁决保持原链（逐字节不变）。守卫：`gui-config-preflight` 的 `missing-game-dir-before-gpu`（断言 exit 2 且不含 GPU 文案）。

1. **启动期校验**（在 `run()` 之前）：`game_dir` 非空 + 是目录 + 含 `AGE.EXE`；否则 **exit 2** 并打一行**玩家能懂**的话
   （"没找到游戏目录：用 amayui.json 的 game_dir 或 --game-dir 指定"）。
2. 把**硬编码探测** `E:\Games\Eushully\天結` 移出发行版（改成 dev 构建的编译期开关），⛔ 不许"猜一个目录先跑起来"
   （`aot_main.cpp:76-84` 的既有口径就是不猜）。
3. 与"配置缺失时弹原生对话框"（`docs/03-emulator/release-packaging.md` §4 结论 ②）接起来：对话框选完写配置再起。
4. ⛔ 不要改成"VFS 为空时返回失败给 guest"—— 那会把一个部署错误伪装成游戏的文件错误。

## 判据

- 缺目录 ⇒ **exit 2**（不是 abort）、stderr 一行点名缺什么、⛔ 不进入 guest 执行。
- 🚧 守卫待定：CLI 级用例（现有 `cli-*` 一类）可在"没有 game_dir"时断言 exit 2 + 文案片段；⛔ 不断言具体路径字符串。
