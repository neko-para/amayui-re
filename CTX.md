# CTX — 交接快照（2026-12-04 10:45 · win32 x64 · 双工作树）

> 本文件只在"换设备 / 看交接"时重建；平时不维护。真源仍是 git + `docs/` + 需求树
> （`pnpm tools requirements plan`）。
> ★ 本版记录 **插件链收口 + A2 core DLL + 两个用户报的缺陷 + 雪景取证** 的现状；
> 上一版（2026-12-03 22:50 · macOS）已被本版整体替换。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **win32 x64**（clang-cl + lld-link 22.1.2 · Ninja · vcpkg · RelWithDebInfo） |
| 工作树 | `E:\Projects\amayui-re` = `main`（真相 + 代码车道）· `E:\Projects\amayui-re-dev` = `dev`（已 ff 到 `main`，工作树干净） |
| HEAD | `5c36b2e` + 本轮收尾提交（见 §1 最后一节） |
| 构建树 | `apps/emulator-lift/out`（**唯一**；`--preset windows-x64`）；`out-user/` 是用户体感产物，⛔ agent 不碰 |
| 关键档 | `LIFT_AOT_CORE_DLL=ON`（win32 默认）· `LIFT_AOT_LTO=ON` + `LTO_ABI=ON` · `LIFT_AOT_SPLIT=8` · `S7_CONTAGION_RELAX=ON` · `GPR_LIVE_FLUSH/SSA=OFF` |
| 产物形状 | `emulator-lift-aot-core.dll` 16,989,184 B（`.text` ≈ 单份 IR，**只导出 `runApp`**）+ `emulator-lift-aot.exe` 330,240 B + `emulator-lift-gui.exe` 1,138,688 B |
| 正在跑 | 无 |

## 1. 本轮完成（插件链 → DLL → 两个缺陷 → 雪景取证）

| 提交 | 内容 |
|---|---|
| `c200f9a` | C2 复审落地：子层取消回设置菜单 / 跨来源同 id 两行 / 用户目录 warn / win32 夹具缺 DLL |
| `f455659` | 插件与打包文档对齐（插件 k/N、摘要层 X=exit 2、已知偏离）+ 发行包 win64 实机 QA 读数 |
| `9073bad` | **A2**：AOT IR 收进 core DLL，两个 exe 变薄壳（win32 默认 ON；改壳重链 1.4 s，touch runtime 99 s） |
| `e99e3a6` | `SYSTEM_DLLS` 补 `mswsock`（win64 plan 恒红，旧形状也红） |
| `716258b` | **崩点**：不再丢「确定 CFG 边」的块边界 leader（`bb_exit` 3 个目标）+ `--verify-split` 判据 5 |
| `a12ef7c` | **关窗**：宿主只投递、不再看门狗抢停（引擎「終了」确认框恢复） |
| `5c36b2e` | 需求树：两个缺陷收口 + mac DLL 形状 / `config_ui` pure 测试开单 |
| 本轮收尾提交 | `ID3DXMesh::DrawSubset` 状态块句柄修复（见 §2 读数）+ `gpu-perspective`/`caps` 两处口径更正 + 本 CTX |

雪景取证（2026-12-04，**结论不是"实现没画雪"**）：
- 存档 018 → SC2060 的这段，脚本把 `global-int 4fdb`（天气型）写成 **3** ⇒ 走 **Leaf** 分支
  （`i328` @`0x432300` → `0x4183F0` `Set3DEffectLeaf`；`i329` 的 `.x` loader → `Scene+0xC614+4i`）；
  **雪 = `4fdb==2` → `i326` → `0x426E10` → `0x418340` → effect 202**（`.rsrc` 里 899 B 的 `technique Snow {…}` 是硬证据）。
- **全库 941 份脚本的 189 个 `4fdb` 写点全是立即数（0×184 / 1×3 / 3×2），没有一处写 2** ⇒ 雪在现有语料里**不可达**；
  "雪是地图数据驱动（`SETL2DMOC` 的 `i341/i345`）"**已被推翻**：`i341`=L2D 模型（`0x427BA0`）、`i345`=L2D 纹理（`0x427CF0`），
  旧证据里的 `4fdb` 是**字面量纹理 id `0x4FDB`**。
- 判据方法更正：AOT 臂把 guest `call` 编成直接 `lift_cc_<callee>` ⇒ **`--until <函数入口 EA>` 恒不命中**
  （负控 `--until 0x415640` 30 s 0 命中、正控 `0x4EDBDE` 命中）⇒ 旧「`--until 0x418340` 0 命中」证据作废，
  `gpu-perspective.md` §9 / `caps.md` 已就地加更正块（保留旧读数）。替代判据：opcode 钩子计数 / `LIFT_AOT_SHIM_TRACE=1`。
- 顺带审出一个真缺陷并已修：`ID3DXMesh::DrawSubset` 把 `IDirect3DDevice9` 对象 EA 当"设备状态块"传给管线 ⇒ **540/540 失败**
  （`0x8876086C`，magic 读成 0）；修 `deviceStateOf` 解析后 **失败 540→0、leaf 真画 0→540 个 primitive**。

## 2. 门禁现状（本机读数，2026-12-04）

- `gui-config-preflight` **211/0** · `plugin-index` **156/0** · `plugin-runtime` **1554/0** · `plugin-field-switch` **53/0**
- `present-window` **305/0** · `message-pump` **54/0** · `lift-aot-split-manifest` **1/1**
- A2 形状那一轮：8 条 spawn 两个 exe 的具名用例 **9/9 passed**；`--help` 与旧形状 **逐字节相同**（CLI 6,711 B / GUI 6,917 B）
- `node tools/package.mjs --plan --platform win64` = **exit 0 / problems 0**（3 条 warning 均先前既有）
- 发行包实机 QA：`--build --platform win64 --write` exit 0（zip 47,165,203 B）；三次玩家布局 `--no-ui` 全 exit 0，
  `[bundle] 477 件 / 107.0 MiB ⇒ 全部一致`、`pin checked=yes`；随包插件装载 / 稀疏禁用 / `--no-ui` 不写配置 都有原文证据
- 构建：`/W4 /WX /permissive-` 在编译行上、**0 warning**；configure 期形状硬闸（DLL 带 `-flto`、壳不许带）实测会红
- `node tools/requirements.mjs validate` = **6/6**；`git status` 干净；**未 push**

## 3. 未做 / 待复核（换设备先看这里）

1. **叶子仍不可见**（mesh 已修）：唯一 leaf 纹理 `0x00BA05C0` 是 BMP 64×64 **静默 stub**（只建不写、像素全零）
   + `MODULATE(TEXTURE,DIFFUSE)` + `SRCALPHA/ONE` ⇒ 叠加 0 色。已开单 `REQ-01M8ZF6KDCFQK0K8JQ0SDE7NP1`
   （补 BMP 16/24/32bpp + DDS 未压缩解码，走既有 lock/unlock 上传；判据 = 像素非全 0 + 同 route 帧 hash 变化 + 截图可见）。
2. **雪景需求单已 dropped**：`REQ-01M7NNNMPFB1GDB52J662Y1CMZ` —— **用户 2026-12-04 确认真机同一点是落叶**，
   而 `4fdb` 全库无写点 = 2 ⇒ 雪（202）现有语料不可达；正文与 dropped_reason 已按取证更正。
   落叶 mesh 那个缺陷已开单 `REQ-01M8ZF6VJQK5KE3PJQBVXA58SF`（done，对应提交 `0b287b2`）。
3. **mac 上的 A2 形状**（`REQ-01M8YJGESTN…`，open）：`.app/Contents/Frameworks` + `@rpath` + `package.mjs` dylib 闭包；
   win32 默认 ON，mac/Linux 默认 OFF。
4. **`config_ui.cpp` 进 pure 测试**（`REQ-01M8YJGF98X…`，open）：对话框 id→行为映射与 F1 调用点回归目前无守卫。
5. `defWindowProcHost(WM_CLOSE)` 仍只 `return 0`（Win32 合同应 `DestroyWindow`）——未开单。
6. pause（控制层）期间点 X 的落点**未取证**（`present.h` 与 `present_sdl.cpp` 注释互相矛盾）。
7. C1b 残余 P2：`plugins.*` id 形状判据在配置/扫描/清单三处各一份；用户目录同 stem ≥3 时 warning 指名不精确。
8. `defects.md` BUG-31 的阳性对照 `--until 0x4B06D0` 与"直接 call 不进派发"有表面张力，需下一轮取证（未动）。
9. **未 push**；`CTX.md` 已按本版整体替换。

## 4. 文档 / 台账落点

- 插件链：`docs/03-emulator/plugin-management.md` · 插件运行时：`plugin-runtime.md` §4.6
- 发行布局与实机 QA：`docs/03-emulator/release-packaging.md` §8
- A2 形状与读数：`docs/03-emulator/aot-lto-evaluation.md` §13
- 派发表缺目标类缺陷：`docs/03-emulator/defects.md` BUG-40
- 关窗口径：`docs/03-emulator/host-pump.md` §6
- 雪/天气/引擎口径更正：`docs/03-emulator/gpu-perspective.md` §9（两处 2026-12-04 更正块）· `caps.md` 同日更正块
- 需求：`REQ-01M8S9QVY…`（插件，done）· `REQ-01M8YJG6PJ…`（bb_exit 崩点，done）· `REQ-01M8YJGC8A…`（关窗，done）·
  `REQ-01M8YJGESTN…`（mac A2，open）· `REQ-01M8YJGF98X…`（config_ui pure，open）· `REQ-01M7NNNMPFB…`（雪景，口径待改写）

## 5. 交接后的第一条命令

```powershell
cd E:\Projects\amayui-re
pnpm tools requirements plan
cd apps\emulator-lift
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --test-dir out -R '^(present-window|message-pump|plugin-index|gui-config-preflight|lift-aot-split-manifest)$' --output-on-failure
```

下一件该做的事（按优先级）：
① 叶子可见性 —— 补 BMP/DDS 上传，判据 = 同 route 帧 hash 变化 + 截图可见（§3-1）；
② 请用户在真机上确认同一点是"落叶"还是"雪"，据此决定雪景单是改口径还是 dropped（§3-2）；
③ mac 上的 A2 形状（§3-3）。
