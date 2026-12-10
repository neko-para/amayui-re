// scripts/plugins/routes/scenario-save18-sc2060.ts —— **复现**「载入存档 18 → SC2060 → 点一下」
// ★ 测试驱动，**不是发行插件**（分类见 README「目录里哪些是发行内容」）。
//
// ★ 为什么有这一条（2026-12-04）：用户实测存档 018 → SC2060 → 点一下 ⇒ AOT 臂停
//   `停在一个派发表里没有的 EA：EA 00479050`（表 35,222 项）。停点是 `Leaf` 析构
//   （`sub_479200` → `sub_479010`）的循环头 `loc_479050` 的回边；取证与修法见
//   `docs/03-emulator/defects.md` 的 BUG-40 / 需求单 `REQ-01M8YJG6PJ2CQFGMPVVFP6ZXBS`。
//   本文件是**无头复现入口**：修复前它必须复现该停点；修复后必须活过 `SURVIVE_MS` 并 exit 0。
//
// 三段组合（与 `scenario-save10-field.ts` 同形）：`bootToTitle(t)` → `loadSave(t, 18, …)` → 本场景。
//   与 FIELD 那条的差别：槽 18、落点脚本 `SC2060.BIN`、以及**点击节奏**（见下）。
//
// ★ SC2060 是 **ADV 文本脚本**（1,256,698 B；`wait-for-input 0` 610 处、**没有** `mouse-callback`
//   / `read-mouse-button`）⇒ 点击 = 推进文本页。它不是 FIELD 那种"主轮询体一直在跑"的形状：
//   载入后脚本先跑一段轮询循环（`label_0005ea64` 一带），**页在等输入时脚本指令不再推进**
//   （`ctx.once({script})` 的 Tick 也就不再来）⇒ 点击必须**在还能拿到 Tick 的那些拍上排队**
//   （输入是排队的：一个读点最多落地一条）。
//   ★ 实测（2026-12-04，pre-fix 二进制）：载入后第 1–7 拍的点被"跳过文字/预热"吞掉，
//     **第 8 拍**的那一下才被当作页推进消费，随即进 `Leaf` 析构 ⇒ 打中 `0x00479050`。
//     ⇒ 本路由按同样节奏点 **CLICKS 次**（间隔 `CLICK_INTERVAL_MS`），⛔ 不是"点一下就好"。
//   ⛔ 坐标不参与判定（SC2060 没有命中区：任意客户区坐标都被 `wait-for-input 0` 消费）；
//      (500,500) 是 1280×720 参考系下的安全点。
//
// 用法（cwd = apps/emulator-lift；存档 018 在第 1 页（槽/10 = 1），页号由 `save.ts` 自己判断）：
//   ./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//     --game-dir ../../links/install --appdata ../../.tmp/sc2060/appdata \
//     --present headless --skip-logo --audio off --time-limit 180 --log-level info \
//     --plugin scripts/plugins/routes/scenario-save18-sc2060.ts
//   ⚠ `--appdata` 必须是**副本**（`.appdata` 是用户自维护素材；⛔ 不改原件、⛔ 不往 `saves/` 写）。
//   ★ 到达证明（修复前）：同一命令行加 `--until 0x00479050` ⇒ `stop : until-ea @ eip=00479050`。
//
// 判据（"点击之后能继续"）：点完**再活 `SURVIVE_MS`** ⇒ `ctx.exit(0)`；期间进程没了 ⇒ stderr 的
//   `stop :` 就是现场（修复前那一版会在 `EA 00479050` 上 `decode-error`）。

import type { PluginModule, RunCtx } from "@amayui/lift-plugin";

import { bootToTitle } from "../lib/chains/boot-to-title.ts";
import { awaitWhere } from "../lib/chains/gates.ts";
import { loadSave } from "../lib/chains/save.ts";

// 点击点（ADV 推进；1280×720 参考系）。SC2060 没有命中区，坐标只需落在客户区内。
const CLICK_X = 500;
const CLICK_Y = 500;
// 等"SC2060 真的成为当前脚本"的上限；载入实测 ~10 s 级。
const READY_TIMEOUT_MS = 60000;
// 点几拍（见文件头：实测第 8 拍的那一下才被页推进消费；这是**读数**，不是业务参数）。
const CLICKS = 8;
// 两次点击之间的墙钟间隔（给页面显示/读点消费留出拍子；实测 500 ms 稳定复现）。
const CLICK_INTERVAL_MS = 500;
// 点完之后还要活多久才算"没崩"（宿主墙钟；**诊断判据**，不是 wait 出来的业务门）。
const SURVIVE_MS = 8000;

// 槽 18 = 存档 `SAVE18.DAT`（页号由 `loadSave` 自己判断；本存档在第 1 页 = 页内行 8）。
const SLOT: number = 18;

// 载入**落点**（工具不猜）：SAVE18 落在 SC2060 这个 ADV 脚本。
const EXPECT: string[] = ["SC2060.BIN"];

const plugin = {
    name: "scenario-save18-sc2060",
    start(ctx: RunCtx): void {
        ctx.task(async (t) => {
            const titleTick = await bootToTitle(t);
            await loadSave(t, SLOT, { expect: EXPECT }, titleTick);
            log.info(`scenario-save18: SC2060.BIN reached ⇒ 点 ${CLICKS} 拍（每拍 move+click）`);
            for (let i = 0; i < CLICKS; i += 1) {
                const tick = await awaitWhere(
                    t,
                    { script: "SC2060.BIN" },
                    `scenario:click-${i}`,
                    READY_TIMEOUT_MS,
                    "scenario-save18",
                    "timeout",
                );
                log.info(`scenario-save18: click ${i} @ pos=0x${tick.now.pos.toString(16)}`);
                tick.input.move(CLICK_X, CLICK_Y);
                tick.input.click(CLICK_X, CLICK_Y);
                if (i + 1 < CLICKS) await t.delay(CLICK_INTERVAL_MS);
            }
            await t.delay(SURVIVE_MS);
            log.info(`scenario-save18: ${CLICKS} 次点击之后 ${SURVIVE_MS} ms 仍在跑`);
            t.exit(0, "scenario-save18: survived");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
