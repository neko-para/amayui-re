# 发行入口拆两个 target：CLI（emulator-lift-aot）与 GUI（配置界面）共享 core 静态库

- id: REQ-01M8S9WE3C9C5GHNPNBVF2E9MX
- type: req
- status: doing
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- tags: [emulator-lift, release, cmake, ui]

## 一句话

发行入口**不是**把两种模式塞进一个二进制，而是**两个 target、共用同一批核心静态库**：
`emulator-lift-aot`（CLI，开发 / CTest 用，行为一个字节都不变）+ 新 **GUI target**（发行包入口，带配置界面，**启动时总是弹配置界面**）。

## 已裁决（用户 2026-12-02）

> "我们是两个 target…共同链接核心的静态库，没有必要强行将两个发行模式拼在一起。另外，可以先按照 gui 模式下启动总是弹配置界面的形式来做，不然用户后续没有位置打开了。"

- 现有静态库：`emulator-lift-core`（`CMakeLists.txt:89`）· `emulator-lift-runtime`（`:132`）；CLI = `emulator-lift-aot`（`:377`，`aot_main.cpp` + `aot_host.cpp`）。
- 放弃的两种形状（评估见 `docs/03-emulator/entry-binary.md`）：① 一个二进制兼两模式（要发行标记门 + `--no-config` 才能不污染 CI）；
  ② 外壳 exe + 内嵌 CLI 二进制（双份闭包 / 双份签名 / `exeDir` 错位 / 外壳路径 CI 从不执行）。
- GUI **总是**弹配置界面 ⇒ 顺带解决"发行包带空模板 ⇒ 界面永远死代码"，并给玩家一个**事后改设置**的入口。

## 已实施（2026-12-03）

- `emulator-lift-app` 静态库（`runApp` + AOT 运行期 TU）；CLI 瘦成 `main`；新 `emulator-lift-gui`（发行入口，原生 SDL 对话框配置界面，`--no-ui` 非交互）。CLI `--help` 只新增 `--bundle-dir` 一行（父级允许），其余行为逐字节不变；`gui-config-preflight` 覆盖 GUI 非交互分支。
- ⚠ P2 parity 只做了 1 帧冒烟（CLI/GUI 同 argv：exit/stop/frames 相同；`shim-import generic` 有 +10 计数抖动，未作判据），**未加资产档 CTest**；win RC 未在 win 上编译验证。

1. **core 抽口**：把 `aot_main.cpp` 里"解析 → 装配 → run"抽成可复用入口（如 `int lift::aot::runApp(int argc, char** argv)` 或 options 结构），
   CLI main 退化成 `return runApp(argc, argv)`。
   ⚠ 必须检查可**重复调用**（GUI 里"改设置 → 再跑一次"会调两次）：全局 / 静态状态 · `std::atexit` · signal / SEH handler ·
   退出码映射 · `--user-run` 锁的建立与释放（`aot_main.cpp:440` 一带）。
2. **GUI target**：新 main + 配置界面（`docs/03-emulator/release-packaging.md` §4 的三段式：载入校验 → 自绘模态小窗 → 引库判据）。
   配置与界面**只在 GUI target**；CLI target ⛔ 不读配置、⛔ 不弹窗。
   ★ 资源根 = `distRoot()`：win = exe 目录；mac = `.app` 的**父目录**（分发形态是"一个目录的 zip"，`.app` 只装最小静态件）；
   ⛔ 不把数据放 `Contents/Resources/`。`.app` 单独被拖走（丢了兄弟目录）⇒ 响亮报错"包不完整"。
3. **CI 覆盖**：至少一条 CTest 跑 GUI target 的**非交互**分支（`--no-ui` 或等价），断言 exit 码 + 一行 stdout。⛔ 不靠人工点击。
4. **共享不变量**：`--help` / 未知参数 / `--user-run` 锁 / 退出码映射必须走**同一份 core**（⛔ 不许 GUI 再抄一遍）；
   `--present` / `--audio` 等 dev 参数只在 CLI 有意义，GUI 从配置读。
5. **RC / VERSIONINFO 挂 GUI target**（`REQ-01M8S8DVJKQJ788FXRYWHKJY2S` 的图标子项：玩家看到的图标是 GUI 那个 exe）。

## 判据

- **CLI 不变**：同一命令的 exit / stdout / stderr 与改动前**逐字节相同**（现有 155 条 CTest 全绿即可作为大部分证明）。
- **P2**：GUI target + `--no-ui` + 显式 `--exe`/`--game-dir` ⇒ 语义指纹（exit + frames + `stop @ EA` + arena 三分量 + table misses）
  与 CLI target 同 argv **逐位相同** ⇒ 证明 core 只有一份。
- 打包：zip 里只有 GUI target（CLI 不进包）；mac `.app` 的 `CFBundleExecutable` = GUI target。

## 未做 / 待裁

- GUI 的窗口形态（单窗口里"设置 + 启动"还是先设置后游戏）、是否常驻托盘 —— 后续详设。
- 是否也给 GUI 一个"直接开游戏"的快捷入口（跳过界面）—— 待详设。
- `--config <path>` 是否进 v1（载入器唯一的可测入口，不碰 `out/`）。
