# C1b-2+3 关键日志（`.tmp/v13-c1b/c1b-2-3/` 的入库选集）

- 来源：`.tmp/v13-c1b/c1b-2-3/`（gitignored）；2026-12-16 入库。
- 用途：给 `../c1b-2-3-impl.md` 的读数提供原始证据；**不是当前状态表**（进度看需求树 / `CTX.md`）。
- 未入库：`on-aot/lift_aot.part*.ll`（8 份，合计约 333.7 MB）、`red-old/`、`target-test/`、私有 appdata、重复探针、构建中间产物。完整目录在 `.tmp` 侧保留，缺失时按报告里的命令重建。

| 文件 | 是什么 |
|---|---|
| `probe-before-all.log` / `probe-final-all.log` | 改前 / 改后的全分量 `--proto-dabi-probe`（`target-D` 8,319/8 → 8,327/0） |
| `ctest-named-final.log` | 具名 CTest 结果（含 `lift-aot-split-manifest` 的 cap 红） |
| `ctest-split-manifest.log` | `lift-aot-split-manifest` 单独的 cap 失败原文 |
| `node-guards.log` | 5 个被改/新增的 `tools/test/*.test.mjs` 结果（24/24） |
| `red-old-node.log` | 同一批源码守卫跑在 HEAD 旧源快照上的红（14 fail / 10 pass） |
| `red-entry-abi-run.log` / `green-entry-abi-run.log` | `lift-entry-abi` 旧 `lift_abi.cpp` 红（7 failures / 50 checks）/ 新实现绿 |
| `verify-split-on.log` / `verify-ir-on.log` / `verify-hh-on.log` | 目标形状 `--verify-split`（仅 cap 红）/ `--verify-ir-target` / `--verify-host-hook` |
| `lift_aot.split.txt` / `lift_pin.h` | 目标形状的 split 清单与 pin（`ENTRIES=8495`、`FUNCTIONS=8331`） |
| `on-aot.sha256` | 目标 ON 生成物的 sha256 清单（OFF 重新生成与之逐字节相同，见报告） |
| `configure-on.log` / `configure-off.log` / `build-on-generated.log` / `build-off-generated.log` | ON/OFF 对照的 configure / generate 日志 |
| `boot240.log` / `boot240-off.log` | 目标形状 boot-240（ON / OFF）：`@lift_entry_miss target EA 0050C764 (kind=3)`、`frames=0` |
| `lift-check.log` / `requirements-validate.log` | `tools/lift.mjs --check` / `tools/requirements.mjs --validate`（6/6） |
