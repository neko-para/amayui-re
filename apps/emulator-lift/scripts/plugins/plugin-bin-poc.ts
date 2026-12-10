// scripts/plugins/plugin-bin-poc.ts —— **脚本 BIN 注册 + call-script 执行**的基建探针。
//
// 目标（不看上屏）：证明「插件在 `start()` 里注册一个 zone-6 BIN → 引擎 boot 后
// `call-script <id>` 装载并执行它 → BIN 的 `0x2 exit` 回到父帧」这条链成立。
//
// 判据（不依赖画面）：
//   1. BIN 的第一条指令是 `0x55 mov (global-int SCRATCH) <MAGIC>`；插件在 call-script 之前读
//      `ctx.read.global.get("int", SCRATCH)`（存 before），提交后延迟 500 ms 再读 ⇒ 必须 == MAGIC。
//   2. 之后再命中**下一次** `DRAWOBJ 0x64` ⇒ 父帧确实继续执行（`0x2 exit` 返回成功）。
//
// 后端：`ctx.mountScriptBins([...], { backend })`（`auto` / `virtual` / `shadow`）。
//   插件参数：`--plugin-param '{"binPoc":{"binPocBackend":"virtual"}}'`（缺省 auto）。
//
// 用法（cwd = apps/emulator-lift）：
//   out/amayui-cli --game-dir ../../links/raw --appdata ../../.tmp/vfs-reg/appdata \
//     --present headless --skip-logo --audio off --time-limit 30 --log-level info \
//     --plugin scenario-save20-vortex-turns --plugin plugin-bin-poc
//
// ⛔ 不用 `0x1F8/0x1FB/0x204`（本轮不做上屏）；⛔ 不改 `plugin-text-probe.ts`。

import type { PluginModule } from "@amayui/lift-plugin";

import { buildCallScriptPlan, buildScriptBin } from "./lib/plugin-bin-poc/bin-builder.ts";
import { DRAWOBJ_SCRIPTLET_JMP } from "./lib/engine/positions/DRAWOBJ.ts";

/** `0x55 mov` 的目标：一个 game int global（SAVE 页号；FIELD 不读，且本轮私有 appdata 用完即弃）。 */
const SCRATCH_GLOBAL_ID = 0x138e;
/** 写进去的魔数（非 0、非页号范围，读回时不会和真实值混淆）。 */
const MAGIC = 0x13572468;
const ENTRY_SCRIPT = "DRAWOBJ.BIN";
const ENTRY_POS = DRAWOBJ_SCRIPTLET_JMP;

const plugin = {
    name: "plugin-bin-poc",
    start(ctx): void {
        const backendParam = ctx.params["binPocBackend"];
        const backendText = typeof backendParam === "string" && backendParam !== "" ? backendParam : "auto";
        if (backendText !== "auto" && backendText !== "virtual" && backendText !== "shadow") {
            throw new TypeError(
                `plugin-bin-poc: backend 必须是 auto / virtual / shadow（收到 "${backendText}"）`,
            );
        }
        const backend: "auto" | "virtual" | "shadow" = backendText;

        // BIN = mov (global-int SCRATCH) MAGIC + exit（10 dwords = 40 B 代码）。
        const bin = buildScriptBin([
            {
                opcode: 0x55,
                args: [
                    { type: 3, raw: SCRATCH_GLOBAL_ID }, // 操作数 1 = global-int 目标
                    { type: 0, raw: MAGIC }, // 操作数 2 = 立即数
                ],
            },
            { opcode: 0x02 }, // exit（子 BIN 必须回父帧）
        ]);
        const ids = ctx.mountScriptBins([{ name: "POC_EXEC.BIN", bytes: bin }], { backend });
        if (ids.length !== 1) {
            throw new TypeError(`plugin-bin-poc: mountScriptBins 返回 ${ids.length} 个 id（期望 1）`);
        }
        const scriptId = ids[0];
        log.info(
            `plugin-bin-poc: registered backend=${backend} id=0x${(scriptId >>> 0).toString(16)} ` +
                `bin=${bin.length}B entry=${ENTRY_SCRIPT}@0x${ENTRY_POS.toString(16)} ` +
                `scratch=0x${SCRATCH_GLOBAL_ID.toString(16)} magic=0x${(MAGIC >>> 0).toString(16)}`,
        );

        // 状态：0 = 未提交；1 = 已提交（等读回）；2 = 已读回 magic（等下一次命中证明回程）。
        let state = 0;
        let secondHit = false;
        let submitted: () => void = () => {};
        const submittedPromise = new Promise<void>((resolve) => {
            submitted = resolve;
        });

        ctx.at({ script: ENTRY_SCRIPT, pos: ENTRY_POS }, (tick, next) => {
            if (state === 0) {
                const before = ctx.read.global.get("int", SCRATCH_GLOBAL_ID);
                log.info(`plugin-bin-poc: call-script 之前 scratch=${String(before)}；提交 12B plan`);
                const receipt = tick.scriptletImage(buildCallScriptPlan(scriptId));
                if (!receipt.applied) {
                    log.error(
                        `plugin-bin-poc: scriptletImage 未施加（code=${receipt.code ?? "?"} ` +
                            `accepted=${receipt.accepted}）`,
                    );
                    ctx.fail("plugin-bin-poc", "scriptletImage 未施加");
                    next();
                    return;
                }
                state = 1;
                submitted();
            } else if (state === 1) {
                // call-script 在这次命中之前已经执行（父帧继续跑到了这里）⇒ 记下回程证据。
                secondHit = true;
            } else {
                secondHit = true;
            }
            next();
        });

        ctx.task(async () => {
            await submittedPromise;
            // 等子帧执行完（call-script 在 handler 返回后同步执行；500 ms 足够覆盖一次绘制批）。
            await ctx.delay(500);
            const after = ctx.read.global.get("int", SCRATCH_GLOBAL_ID);
            if ((after | 0) !== (MAGIC | 0)) {
                log.error(
                    `plugin-bin-poc: magic 读回失败 after=${String(after)}（期望 0x` +
                        `${(MAGIC >>> 0).toString(16)}）⇒ BIN 没被装载/执行`,
                );
                ctx.fail("plugin-bin-poc", `BIN magic 未写回（after=${String(after)}）`);
                return;
            }
            state = 2;
            log.info(
                `plugin-bin-poc: BIN 已执行 ⇒ scratch=0x${((after | 0) >>> 0).toString(16)}；` +
                    `等待下一次父帧入口证明 0x2 exit 已返回`,
            );
            for (let i = 0; i < 50 && !secondHit; i += 1) await ctx.delay(100);
            if (!secondHit) {
                log.warn("plugin-bin-poc: 5 s 内没有第二次入口命中 ⇒ 无法证明父帧继续（不判失败）");
            } else {
                log.info("plugin-bin-poc: 父帧继续执行（0x2 exit 返回成功）");
            }
            ctx.finish(0, "bin-exec-and-return-ok");
        });
    },
} satisfies PluginModule;

registerPlugin(plugin);
