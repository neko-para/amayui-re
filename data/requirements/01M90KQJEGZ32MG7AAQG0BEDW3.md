# emulator-lift · 拆除 lift_one 运行时重解析 + 源码/target 布局重构

- id: REQ-01M90KQJEGZ32MG7AAQG0BEDW3
- type: req
- status: open
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- tags: [emulator-lift, architecture, aot, lift-one, refactor]

## 一句话

拆除 AOT 的 `lift_one` 运行时重解析逃生口：生成期对每条 guest 指令直接发射语义（或直接调用明确的辅助函数 / 响亮停机），产品运行期不再持有 `Decoder` / `decode_cache`；同时按职责重排全部源码与 target。

## 背景

当前 `lift_gen_emit` 对未 inline 的指令发 `call i1 @lift_one(ptr %cpu, ptr %st, i32 <EA>)`；`lift_one` 在 runtime 里用 `Decoder` + `execInsn` 重解并执行一条 guest 指令。当前生成物有 **276 个** `@lift_one` 站点，产品路径会命中，因此 runtime 必须链 `decode` / `decode_cache`，并让 `AotHost` 暴露 `Decoder`。

这不是目录问题，是执行模型问题：

- AOT 臂承诺“执行来源 = IR / 直接辅助函数 + shim”，`lift_one` 是第三条“运行时解释一条”的路径；
- 生成期已经完整读过同一份 PE，知道指令与操作数，运行期再解一次既慢又扩大产品运行期依赖；
- 生成器与产品共用一个 `emulator-lift-core`，把“构建期分析”和“运行期执行”绑死，进一步掩盖边界。

## 范围

### A. 拆除 `lift_one`

- 生成器对每条指令必须走以下之一：
  1. 直接 inline 发射；
  2. 直接 `call` 一个**按语义命名的 AOT 辅助函数**（如 `lift_x87_*` / `lift_rep_*` / `lift_atomic_*`），参数就是已解析的操作数，不再传 EA 让宿主重解；
  3. 无法安全实现 ⇒ 生成期响亮失败（不是静默退回运行时解释）。
- 删除 `lift_abi` 的 `lift_one`、`decode_cache`、`AotHost::decoder()` 的产品路径；`Decoder` 只允许出现在 build-time `lift-gen` / `closure` 与分析工具。
- 产品 AOT/core 的依赖闭包里不得再有 `decode` / `decode_cache`（测试/`session` 面另行保留）。
- 用真生成物检查：`rg '@lift_one' out/aot/*.ll` = 0；再跑语义指纹（exit / frames / stop / arena / table misses）与现有 AOT e2e。

### B. 源码与 target 重排

- 先落一份**可审的设计**（`docs/03-emulator/architecture.md`）：目录职责、依赖方向、target 归属、迁移阶段；当前只读审计在 `.tmp/arch/design.md`，需提炼成入库文档。
- 目录至少拆清：
  - AOT 生成（gen/closure/IR）与 AOT 运行时执行分开；
  - 产品入口/配置不再放在 `aot`；
  - 游戏内 UI 与 GUI 启动器分开；
  - guest Win32 API shim、Win32 对象模型、host 平台、执行核心分开。
- `emulator-lift-app` / `emulator-lift-app-config` 这种为 CLI/GUI 共享而造的中间层取消，归入运行期模块。
- GUI 是产品，不是开发工具：不解析 CLI 参数、不暴露全部开关、不做 GUI 点击/截图测试。
- 命名按已定方向：IR 工具 `lift-*`；运行期 `shimcore` / `shim`；产品 `age`（libage）/ `age-cli` / `age-gui`；测试目标与 CTest `test-*`。最终命名先经用户确认再全局替换。
- 只为测试拆出来的 header/target 要复审：明确且不会修改的算法不强行拆测试；零散测试 target 先怀疑是否该存在，不为了覆盖率保留。

## 判据

- 生成物：`rg '@lift_one' out/aot/*.ll` = 0；`lift_one_sites` 统计为 0。
- 产品闭包：AOT core/DLL 的链接闭包不含 `decode` / `decode_cache`；`lift_abi` 不再依赖 `HostServices::decoder()`。
- 行为：AOT headless 与 TITLE→Quit e2e 的语义指纹与改造前一致；原有 276 个站点对应的指令逐类有直接发射/辅助函数/响亮停的归属表。
- 结构：`aot` 只放生成与 AOT 执行；`gui` 只放产品启动器；`ui` 只放游戏内 UI；`shim`/`shimcore`/`host`/`core` 边界写入架构文档；target 名按用户裁决。
- 构建：目标平台 configure + 具名 target 构建通过；只跑改动面 CTest，不把全量 ctest 当门禁。

## 未做 / 风险

- 276 个站点的逐类迁移是主工作量；x87 环境/80 位格式、guest 原子、特殊移位计数等需要新的直接辅助函数，不能只做文本替换。
- `lift_one` 删除后，部分当前“能跑但未 inline”的指令会变成生成期硬失败；需要先列覆盖表，再决定哪些补辅助函数、哪些明确不支持。
- 源码迁移会动 include 站点、CMake target、测试锚点与工具路径；必须按阶段做，不一次性全搬。
- GUI 无 CLI 后，现有依赖 `--no-ui` / `--config` 的 GUI 子进程 preflight 用例要删除或改成纯模型；不新增 GUI 测试。
