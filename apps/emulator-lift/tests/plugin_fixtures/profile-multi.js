// v2 夹具 · per-plugin profile（`plugin/profile-per-plugin` / `plugin/profile-disabled`）。
//
// 注册序（= 下标 = readout 顺序）：0 settings（内置，Fixture 预载）· 1 profile-alpha · 2 profile-beta ·
// 3 profile-alpha。
//   #1 `profile-alpha`：start（装两条 at）+ render
//   #2 `profile-beta` ：start（装一条 at，**无** render）
//   #3 `profile-alpha`：start（空）+ render —— **同名探针**（只有下标能区分 #1 / #3）
// mode（ctx.params.mode；只影响 start 的断言，不改变注册数量）：
//   "two"（缺省）：verify `available === true` 且 `plugins()` 的形状；
//   "off"：verify `available === false` 且 `plugins()` / `resetPlugins()` **都抛 TypeError**。
//
// 判据（红了意味着什么）：
//   · 形状：账与注册项脱节（漏建 / 错位）／同名注册被合并／API 在关着时返回空表或一片 0；
//   · POS_RESET：`resetPlugins()` 之后仍有非 0 计数（跨代样本漏进新代）。
const SCRIPT = "FIELD.BIN";
const POS_A = 0x0100;      // = tests 的 kInstrPos
const POS_RESET = 0x0140;  // = tests 的 kProfileResetPos

function verifyProfileShape(ctx) {
    const mode = ctx.params.mode === undefined ? "two" : ctx.params.mode;
    const bad = [];
    if (mode === "off") {
        if (ctx.profile.available !== false) bad.push("available:" + String(ctx.profile.available));
        for (const fn of ["plugins", "resetPlugins"]) {
            let typeError = false;
            try {
                ctx.profile[fn]();
            } catch (e) {
                typeError = e !== null && e !== undefined && e.name === "TypeError";
            }
            if (!typeError) bad.push(fn + ":not-type-error");
        }
        if (bad.length !== 0) ctx.fail("profile-off", bad.join(","));
        return;
    }
    if (ctx.profile.available !== true) bad.push("available:" + String(ctx.profile.available));
    const rows = ctx.profile.plugins();  // ★ 在 start 里读：Run 侧入口 + Run 未终态
    if (rows === null || rows === undefined || typeof rows.length !== "number") {
        bad.push("plugins:not-array");
    } else {
        if (rows.length !== 4) bad.push("rows:" + String(rows.length));  // settings + 3
        for (let i = 0; i < rows.length; i += 1) {
            const r = rows[i];
            if (r.index !== i) bad.push("index:" + String(i) + ":" + String(r.index));
            for (const k of ["calls", "totalNs", "maxNs", "lastNs"]) {
                if (
                    typeof r.start[k] !== "number" ||
                    typeof r.tick[k] !== "number" ||
                    typeof r.render[k] !== "number"
                ) {
                    bad.push("counter:" + String(i) + ":" + k);
                }
            }
        }
        // 同名两条**都**在（index 不同）—— 这就是"下标才是键"的正面读数。
        if (rows.length === 4 && rows[1].name === rows[3].name) {
            // ok
        } else if (rows.length === 4) {
            bad.push("duplicate-name-not-preserved");
        }
    }
    if (bad.length !== 0) ctx.fail("profile-shape", bad.join(","));
}

// #1：start（两条 at）+ render
registerPlugin({
    name: "profile-alpha",
    start(ctx) {
        verifyProfileShape(ctx);
        if (ctx.params.mode === "off") return;
        ctx.at({ script: SCRIPT, pos: POS_A }, (tick, next) => {
            next();
        });
        ctx.at({ script: SCRIPT, pos: POS_RESET }, () => {
            ctx.profile.resetPlugins();
        });
    },
    render(ctx) {
        // 一点点工作；⛔ 不断言具体 ns。
        ctx.ui.state.renderTicks = (ctx.ui.state.renderTicks | 0) + 1;
    },
});

// #2：start（一条 at，**无** render）
registerPlugin({
    name: "profile-beta",
    start(ctx) {
        if (ctx.params.mode !== "off") ctx.at({ script: SCRIPT, pos: POS_A }, () => {});
    },
});

// #3：与 #1 **同名**（index = 3）；start 空 + render（同一个 verify 幂等）
registerPlugin({
    name: "profile-alpha",
    start(ctx) {
        verifyProfileShape(ctx);
    },
    render(ctx) {
        ctx.ui.state.renderTicks2 = (ctx.ui.state.renderTicks2 | 0) + 1;
    },
});
