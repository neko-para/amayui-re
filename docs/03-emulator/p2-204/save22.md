# SAVE22：第 8 回合旋涡 HUD 到上限 —— 只读验证

- 时间 / 平台：2026-12-08 13:36–13:42，macOS arm64。
- 构建产物：`apps/emulator-lift/out/amayui-cli`（2026-12-08 12:17）；**没有重建**。`scripts/plugins/bins/HUD.BIN`（3100 B）在场。
- 体验锁：跑前 / 跑后各一次 `node tools/experience.mjs status` = **INACTIVE**；没有杀任何进程。
- 改动面：本会话只多了 `.tmp/p2-204/save22/` 下的产物 + 本文件；`saves/`、`apps/emulator-lift/scripts/`、`out/` 与 git index 都没动（`git status --porcelain saves/ apps/emulator-lift/scripts/` 为空）。工作树里其它的 `M`（`src/aot`、`src/gen`、`docs` 等）是别的车道在跑的改动，与本轮无关。

## 命令

```bash
# 0) 私有 appdata（源 saves/ 只读，只 cp）
cd /Users/nekosu/Documents/Projects/amayui-re
SAVE_DIR=".tmp/p2-204/save22/appdata/Local/Eushully/天結いキャッスルマイスター/SAVE"
mkdir -p "$SAVE_DIR"
cp saves/SAVE22.DAT saves/SAVE22.STH "$SAVE_DIR/"
# ★ 见 异常①：该路由把槽号写死成 20 ⇒ 同一份字节再放一份到槽 20（sha256 相同）
cp saves/SAVE22.DAT "$SAVE_DIR/SAVE20.DAT"; cp saves/SAVE22.STH "$SAVE_DIR/SAVE20.STH"

# 1) turns=0 基线（cwd = apps/emulator-lift）
cd apps/emulator-lift
out/amayui-cli --game-dir ../../links/raw --appdata ../../.tmp/p2-204/save22/appdata \
  --present window --present-hidden --skip-logo --audio off --time-limit 240 --log-level warn \
  --plugin scenario-save20-vortex-turns --plugin vortex-hud \
  --plugin-param '{"save":{"slot":22},"vortexTurns":{"turns":0,"holdMs":2000}}' \
  --present-screenshot ../../.tmp/p2-204/save22/turn7.bmp

# 2) turns=1（同 appdata，只改 turns 与输出名）
out/amayui-cli --game-dir ../../links/raw --appdata ../../.tmp/p2-204/save22/appdata \
  --present window --present-hidden --skip-logo --audio off --time-limit 240 --log-level warn \
  --plugin scenario-save20-vortex-turns --plugin vortex-hud \
  --plugin-param '{"save":{"slot":22},"vortexTurns":{"turns":1,"holdMs":2000}}' \
  --present-screenshot ../../.tmp/p2-204/save22/turn8.bmp

# 3) 对照（证明 save.slot 对该路由无效）：只放 SAVE22 的 appdata
mkdir -p .tmp/p2-204/save22/appdata-slot22-only/Local/Eushully/天結いキャッスルマイスター/SAVE
cp saves/SAVE22.DAT saves/SAVE22.STH .tmp/p2-204/save22/appdata-slot22-only/Local/Eushully/天結いキャッスルマイスター/SAVE/
# 同 1) 的命令，只把 --appdata 换成 appdata-slot22-only ⇒ slot22-literal.log

# 4) 截图：--present-screenshot 实际写 BMP（见 异常②）⇒ 转真 PNG
cd .tmp/p2-204/save22
sips -s format png turn7.bmp --out turn7.png
sips -s format png turn8.bmp --out turn8.png
```

两次 run 都 `exit=0`；`vortex-hud: mounted HUD.BIN id=0x6000000` 在场，且全程没有 `scriptletImage 未施加` 警告。

## 读数

turns=0（`.tmp/p2-204/save22/turn7.log`）：

```
[plugin plugin] warn: scenario-save20-vortex-turns: FIELD ready b236=7 map=0x2b click=(1220,45) turns=0
[plugin plugin] warn: scenario-save20-vortex-turns: initial b236=7 map=0x2b points=3 p4 names=木精ユイチリ 出 2 / 上限 3 次: 1 回合 (start=0 interval=4 turn=7) | p5 names=水精ティエネー 出 3 / 上限 8 次: 2 回合 (start=0 interval=3 turn=7) | p6 names=ハルピュア 出 2 / 上限 6 次: 1 回合 (start=0 interval=4 turn=7)
```

turns=1（`.tmp/p2-204/save22/turn8.log`）：

```
[plugin scenario-save20-vortex-turns] warn: scenario-save20-vortex-turns: click #1 at (1220,45) — 等 b236 从 7 变化
[plugin scenario-save20-vortex-turns] warn: scenario-save20-vortex-turns: MES hint（b236 仍=7）⇒ 右键中心 (640,360) 关闭
[plugin scenario-save20-vortex-turns] warn: scenario-save20-vortex-turns: click #1 生效 — b236=8
[plugin scenario-save20-vortex-turns] warn: scenario-save20-vortex-turns: after-click:1 b236=8 map=0x2b points=3 p4 names=木精ユイチリ 出 3 / 上限 3 已达上限 (start=0 interval=4 turn=8) | p5 names=水精ティエネー 出 3 / 上限 8 次: 1 回合 (start=0 interval=3 turn=8) | p6 names=ハルピュア 出 3 / 上限 6 次: 4 回合 (start=0 interval=4 turn=8)
[plugin plugin] warn: scenario-save20-vortex-turns: 1 次结束回合完成 ⇒ b236=8
```

截图（窗口 1280×720；BMP 是原始 dump，PNG 是 `sips` 转的真 PNG）：

- `.tmp/p2-204/save22/turn7.png` / `turn7.bmp` —— 回合读数 **7/30**，无 HUD 面板（见 异常④）。
- `.tmp/p2-204/save22/turn8.png` / `turn8.bmp` —— 回合读数 **8/30**，右上渦面板在。
- 放大件：`panel_nn.png`（面板区 6× 最近邻）、`label_nn.png`（标签行 20×）、`panel8.png`、`label8.png`。

## 判定

- **第 8 回合确实到达上限**，且是**右上角那个渦**：p4 `names=木精ユイチリ`；面板深色底 rect 实测 (790..1013, 90..151)，渦本体紫色旋涡实测 (808..871, 152..175)（中心 ≈ (840,163)）⇒ 面板贴在渦的引擎 dst 正上方。
- **已出 == 上限成立**：`出 3 / 上限 3`；插件快照标签 = `已达上限`（`lib/vortex.ts:135` 的简化字文本），HUD 面板标签 = CP932 `已達上限`。
- turn8.png 面板逐行（原图 1:1，`panel_nn.png` 放大核对）：
  1. `木精ユイチリ`
  2. `出 3 / 上限 3`
  3. `已達上限` —— HUD.BIN 字符串区按 v4 规则（字节 XOR 0xFF 的 CP932 串）逐字节解出 = `9b df 92 42 8f e3 8c c0` = `已達上限`，`0x9242` 正是 JIS 形「達」；10 px 的字形很密、`label_nn.png` 里第 2 字上方仍见「土」的短横，与 `達` 一致（不是简化字「达」；「达」根本编不进 CP932）。
- 面板观感：`#101820` 深色底、白字、三行左对齐、无溢出/错位；同屏另外两个渦（p5 右下 / p6 左下）不在相机内，没有面板，符合"面板只贴可见渦"。
- 载入的确实是 SAVE22 内容而不是 SAVE20 本身：`b236=7`、p4 `出 2`（既有对照 `.tmp/parent-hud-check/after-pathfix.png` 里 SAVE20 是 1/30、`出 1 / 上限 3`），且 appdata 槽 20 的字节 sha256 与 `saves/SAVE22.DAT` 相同（`77da2347…`）。

## 异常 / 未做

① **`scenario-save20-vortex-turns` 把槽号写死成 20**（`routes/scenario-save20-vortex-turns.ts:49` `const SLOT = 20`），`--plugin-param '{"save":{"slot":22}}'` 对它**无效**。实测（只放 SAVE22 的 appdata）：`load-save: save file missing: …/SAVE20.DAT (slot 20)`（`slot22-literal.log`）⇒ 本轮把 SAVE22 字节以 `SAVE20.*` 名字放进**私有** appdata 才跑起来；源 `saves/` 未动。若以后要真按槽号跑，得给该路由加 `slot` 参数（本轮禁改，未做）。
② `--present-screenshot` 的扩展名不参与判断，内容永远是 BMP（`src/win32-obj/present_sdl.cpp` `SDL_SaveBMP`）⇒ 直接写 `.png` 会得到一张 BMP；本轮先写 `.bmp` 再用 `sips` 转 PNG。
③ 结束回合后弹了 SAVE20 家族的 MES 提示（插件 `MES hint` 行），由右键 (640,360) 关掉；turn8.png 里无残留弹窗（有弹窗时会盖住面板）。点击 #1 一次即生效，未触发"b236 不变 ⇒ 重试"。
④ turns=0 的基线截图**没有** HUD 面板：相机不在三个渦的屏幕范围内（面板贴在渦的引擎 dst，出屏就没有）。"面板在"的判据由 turns=1 截图承担；这不影响快照读数（points=3 时三个点都在）。
⑤ 快照行标签（`lib/vortex.ts`，简化字 `已达上限`）与 HUD 面板标签（HUD.BIN，CP932 `已達上限`）是两份文本源，读数时按各自的源记，别互相当证据。
⑥ 没跑 turns=2（turns=1 已到上限）；没跑全量测试 / CTest；没改源码、没构建、没 commit / git add、没写 `saves/`。
