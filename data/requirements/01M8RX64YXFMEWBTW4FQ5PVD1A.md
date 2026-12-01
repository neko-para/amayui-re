# 🐞S3 场景插件无法显式停机：~15 s 的场景每次拖到 --time-limit（100 s+）

- id: REQ-01M8RX64YXFMEWBTW4FQ5PVD1A
- type: bug
- status: done
- parent: REQ-01M8FP9GQBMA7K6JBTQ4YZZ6JB
- verify: apps/emulator-lift/tests/plugin_e2e.cpp#plugin/exit-stops
- repro: apps/emulator-lift/src/plugin/plugin_host.cpp#PluginHost::finish
- severity: S3
- tags: [emulator-lift, plugin, tooling]

## 一句话

场景插件没有**显式停机**能力：`t.finish(code, reason)` 只记录、不置停，于是"跑完了"的场景仍然一路跑到 `--time-limit`，
把 ~15 s 的场景拖成 100 s+。

## 归因（已证明）

- 两个场景驱动都用 **`t.finish`**、从未用 `t.quit`：`.tmp/aot-412290/reign-place.ts:158`（失败分支 `:129`）、
  `scripts/plugins/routes/scenario-fellow-switch.ts:220`（门超时经 `lib/gates.ts:39-41` 的 `ctx.finish(5, …)`）；
  另两个 tracked 驱动同形（`scenario-save07-battle.ts:107` / `scenario-save10-field.ts:87`）。
  `rg '\.quit\(' scripts/plugins` 只命中 `quit-at-title.ts:8` 的注释。
- `PluginHost::finish`（`apps/emulator-lift/src/plugin/plugin_host.cpp:681`）只置 `finished_` / 记 code / `releaseRunHooks()`：
  **不写 `*stop_flag_`、也不打任何一行**；只有 `quit()`（`:689`）写 `*stop_flag_ = true`。
- 既有读数（`.tmp/aot-412290/run-4.log`）：`rp: done` 在 frame `n=530` / `t_ms=13117`（13.1 s），
  随后 `stop : time-limit` 在 `n=6370` / `t_ms=119991` ⇒ 场景结束后又跑了 **~106.9 s / 5,840 帧**。

## 设计裁决（2026-12-01，`.tmp/plugin-exit/design.md`，`IMPLEMENT(b)`）

- 新增 **`t.exit(code, reason?)`**（保留 `finish` 的 R3 口径，不改它的语义）：

  | | `exit(0)` | `exit(n≠0)` | `quit` |
  |---|---|---|---|
  | `AotStop` / 名字 | `PluginExit` / `plugin-exit` | 同左 | `Stopped` / `stopped` |
  | `r.ok()` / 汇总 | true / 正常结局 | **false** / 非正常结局 | true |
  | 宿主 exit | 0 | **2** | 0 |

- `code` 进 `r.detail`（`plugin: exit (code 5)`）+ stderr 一行；非 0 → exit 2 沿用 `runtime/guest_exit.h` 的既有口径。
- **优先级**：控制层 `serve()` 先；plugin `exit`/`quit` 在**块顶**先于 `--time-limit` / 关窗 / `--until` / `--max-insns`；
  但块内 guest `ExitProcess` 与 `--max-frames` 会先 break（不再回块顶）。`--user-run` 不参与停机判据、也不拦 `exit`。
- 迁移：3 个 tracked 驱动 + `lib/gates.ts:39-41` 的终点点改用 `exit`；`.tmp/…/reign-place.ts` 是本地件，需手改。
- `rg` 确认 `t` 的完整方法表（`script_quickjs.cpp:2279-2386` 注册、`:5201-5247` 的 `finish`/`quit` 绑定）里**没有 `exit`**。

## 判据 / 守卫（不用墙钟）

- 扩展顶层 `plugin-headless`（`tests/plugin_e2e.cpp`）+ 夹具 `tests/plugin_fixtures/exit.js`：TITLE 门后 `t.exit(0)`，
  参数 `--max-frames 1000 --time-limit 120 --log-level info`。断言：exit 0 · `stop : plugin-exit` + `— plugin: exit` ·
  不含 `达到 --time-limit` / `— max-frames` · `frames N < 1000` · stderr 有 `[plugin exit]`。
- **改动前红**：今天 `ctx.exit` 是 `undefined` ⇒ TypeError ⇒ Run 失败但**不置停**，进程停在 `--max-frames 1000`（或 time-limit）。
- `mutate-check`：删 `PluginHost::exit` 里那行 `*stop_flag_ = true;` ⇒ 停因变回 `max-frames`/`time-limit`、`frames=1000`，点名该夹具。

## 影响面 / 未做

- 代码：`ui/plugin.h` · `script_quickjs.cpp`（`jsCtxExit` + `buildRunCtx` 注册，`t.*` 绑定表同步）· `plugin_host.{h,cpp}` ·
  `aot_host.h`（`PluginExit` / `stop_source` / `stop_code` / `ok()`）· `aot_run.cpp`（名字表 + 块顶分支）· `aot_main.cpp`（接线 + 退出码）·
  `plugin.d.ts` · `gates.ts` · 3 个 scenario 路由。
- 测试/文档：`plugin_e2e.cpp` + 夹具 · `plugin_runtime.cpp`（in-process）· `plugin_field_switch.cpp:142-143` 的静态禁令加 `ctx.exit` ·
  `aot_stress_fellow_switch.cpp` 的 `run=finished` 是**陈旧 readout**（`plugin_host.cpp:720` 只打名字）⇒ 改 `stop : plugin-exit` ·
  `docs/03-emulator/plugin-runtime.md` 加 `### 4.14b` + §4.5/§6 表 · `scripts/plugins/README.md` · `tools/mutate-check.mjs`。
- 未做：不改 `finish`；不决定 `quit` 是否退化；不透传任意进程码；不设计"Run 自然 done 自动停"；不碰多 Run（C5）。

## 收口（2026-12-01）

- 新增 `t.exit(code, reason?)`（`RunCtx` + QuickJS 绑定 + `plugin.d.ts`），停因 `AotStop::PluginExit` / `plugin-exit`；
  `exit(0)` ⇒ `r.ok()` 真 / 宿主 exit 0；`exit(n≠0)` ⇒ 非正常结局 / 宿主 exit 2；`finish` 的 R3 与 `quit` 的停因未动。
- 迁移：`lib/gates.ts` + 三个 tracked scenario 驱动改用 `exit`；`.tmp/aot-412290/reign-place.ts` 是本地件（需用户手改）。
- 守卫：e2e case `plugin/exit-stops`（`tests/plugin_e2e.cpp`）+ 夹具 `tests/plugin_fixtures/exit.js` + in-process `caseExit`。
- 实测：`ctest -R plugin-headless` **Passed 154.56 s**（含新 case）；`pnpm typecheck` 五链绿；
  一次性变异（删 `*stop_flag_ = true;`）**红**、还原后绿（**按 §9 决策不入 `mutate-check` 清单**：这条属于控制面接线、
  且守卫本身已钉死两个失败模式，不为它付每次 4 分钟的永久变异代价）。
- 停点/耗时：FELLOW 6 窗 **16.31 s**（`stop : plugin-exit`、`frames=91`）、save07 **16.36 s**（`frames=105`）——
  此前同场景要空转到 `--time-limit`（180 s / 100 s+）。
- 未做：`aot-stress-fellow-switch` 本轮 configure 未注册（`LIFT_STRESS` 关）；`.tmp` 本地件需用户手改。
