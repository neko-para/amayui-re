# CTX — 交接快照（2026-12-03 22:50 · macOS arm64 · 单树 main）

> 本文件只在"换设备 / 看交接"时重建；平时不维护。真源仍是 git + `docs/` + 需求树
> （`pnpm tools requirements plan`）。
> ★ 本版记录 **插件链（设置 schema / 预算 / 枚举 / 启停 / 启动配置界面）** 的收口状态。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | macOS arm64（Darwin 25.3，Apple clang；**只有 `main` 一棵树**，没有 `dev`） |
| HEAD | `5509d667` + 本轮文档/台账提交（见 §2） |
| 构建树 | `apps/emulator-lift/out`（**唯一**；`--preset macos-arm64`） |
| 默认档 | `LIFT_AOT_S7_CONTAGION_RELAX=ON` · `LIFT_AOT_GPR_LIVE_FLUSH=OFF` · `LIFT_AOT_GPR_SSA=OFF` · `LIFT_AOT_HOST_DEPTH_GUARD=OFF` |
| 正在跑 | 无 |

## 1. 本轮完成（插件链）

产品行为与落点见 **`docs/03-emulator/plugin-management.md`**（现行口径，含手工 QA 配方）；
协议细节见 `docs/03-emulator/plugin-runtime.md` §4.6；发行布局见 `docs/03-emulator/release-packaging.md`。

| 提交 | 内容 |
|---|---|
| `0612cc96` | module 求值加独立预算（2 s / 1 亿条，RAII 恢复；失败点名 entry） |
| `1a03a424` | `registerPlugin({settings})` 声明式 schema；宿主装载期归一并写 `settings.schema`；删 JS 写侧 |
| `2b828d81` | 设置缺省只留 schema 一份（`settingDefault` + 静态契约） |
| `1c50ac72` | `REQ-01M8S98…` 收口（缺省双真源） |
| `3805b5d3` | 插件管理单记录 C1a 收口（后续 C1b/C2 已补齐） |
| `ca7d8b89` | 发行插件清单 + 打包 + 用户脚本扫描 + `plugins` 启停 + GUI 自动装载 |
| `5509d667` | 启动配置界面：插件列表 / 来源 / 状态 / 启停，切换本次启动生效 |

## 2. 门禁现状（本机读数）

- `ctest -R '^plugin-index$'`：**Passed**
- `ctest -R '^gui-config-preflight$'`：**Passed**（207 checks；含 `plugin-ui-model` + 4 条 `--no-ui` 子进程）
- `ctest -R '^plugin-field-switch$'`：**Passed 20.77 s**（设置缺省静态契约 + 常驻段）
- `ctest -R '^plugin-runtime$'`：**1545 checks / 1 failure** —— 唯一失败是**既有 flaky**
  `plugin/config-host-pause`（本机默认 QoS 下 `host_pause_ns ≈ 300–430 µs < 500 µs`；HEAD 也红，
  与本轮无关）。新用例 `module-load-budget` / `module-load-big-table` / `settings-*` 全绿。
- `pnpm typecheck`：C1a 那轮 6 条链全过；C2 无 TS 改动（未跑）。
- `node tools/requirements.mjs validate`：**6/6**。
- `node --test tools/test/package.test.mjs`：**23 pass / 0 fail**；`node tools/package.mjs --plan`
  = 477 products / 插件 1 条 / 插件文件 11。
- 反证：module 预算、设置缺省、C1b 禁用决策、C2 的 `setPluginEnabled` 各做过一次"改坏 ⇒ 对应用例红 ⇒ 还原"。

## 3. 未做 / 待复核（换设备先看这里）

1. **C2 的独立变更复审没有单独成行**：本轮由实现者自测 + 父级抽检（读 diff / 跑具名用例 / 一次反证）
   收口；若换设备后要继续，建议另派一个**非实现者**复审
   `src/aot/app_plugin.h`、`src/ui/config_ui.cpp`、`src/aot/aot_app.{h,cpp}` 的 C2 diff。
2. **交互点击未自动化**：启动配置界面没有 CTest 注入点（没有 `--ui-answer` 后门）。按
   `docs/03-emulator/plugin-management.md` §8 在 mac / win 各手点一次：按钮顺序、X 关闭、长正文换行、
   无父窗口焦点、只读介质写失败。这是当前最大的人工验证缺口。
3. **发行包实机 QA 未做**：用打包产物（含 `resources/plugins/**` + `index.json`）跑一次"启用随包插件"，
   确认内置 `settings` 根、manifest 校验、用户脚本目录在玩家布局下成立。
4. **win32 `/W4 /WX` 未验**：本轮只在 macOS clang 编过；换设备先
   `cmake --preset windows-x64 && cmake --build --preset windows-x64`。
5. **既有 flake**：`plugin-runtime` 的 `plugin/config-host-pause` 在本机默认 QoS 下会红；不要当回归，
   也不要为它改弱判据（预存问题，另开单）。
6. **C1b 复审留下的 P2（非阻塞）**：`--plugin` 指向被禁用随包项时没有一行 warn；`plugins.*` 的 id 形状
   判据在配置 / 扫描 / 清单三处各一份；用户目录同 stem ≥3 时 warning 指名不精确；用户目录不可读与空目录
   不可区分。需要时再收。
7. **启动界面只做启停**：逐项设置值仍在游戏内 HUD 设置页（`settings.schema`）；不要在本界面加逐项表单。
8. 未 push。

## 4. 文档 / 台账落点

- 插件产品行为：`docs/03-emulator/plugin-management.md`
- 插件运行时协议：`docs/03-emulator/plugin-runtime.md` §4.6 / §4.18
- 发行布局与打包：`docs/03-emulator/release-packaging.md`
- 设置模型评估（历史快照）：`docs/03-emulator/settings-model.md` · `docs/03-emulator/plugin-schema.md`
- 需求：`REQ-01M8S9QVY…`（插件管理，done）· `REQ-01M8S9QVBJ…`（module 预算，done）·
  `REQ-01M8S98VP1…`（缺省双真源，done）· 父单 `REQ-01M8S8DVJ…`（发行产物，doing）
- ★ 本轮**新增/改写的文档不再引用仓库临时目录**；仓库历史文档里仍有当时的临时读数路径，属于历史记录，
  不要把它们当现行输入。

## 5. 交接后的第一条命令

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
pnpm tools requirements plan
ctest --test-dir apps/emulator-lift/out -R '^(plugin-index|gui-config-preflight|plugin-field-switch)$' --output-on-failure
```

下一件该做的事：按 `docs/03-emulator/plugin-management.md` §8 做两平台启动界面手工 QA；
若 QA 发现按钮/写回问题，再回来改 `config_ui.cpp` / `app_plugin.h`（纯模型先加断言）。
