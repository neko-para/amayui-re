// 本单夹具（REQ-01M8S98VP1CK29T9GTG56X5EWY）· `plugin/settings-default`：
// **读点缺省 = schema default（只有一份真源）**
//
// 判据（红了意味着什么）：插件读值时传的 fallback 与它自己声明的 `entries[k].default` 漂了 ——
//   设置页按 schema 显示 `n=10`、插件实际按 `5` 跑，而两边都不报错、没有日志（静默 S3）。
//
// 形状：schema 写 `n.default=10` / `b.default=true`；读点先传**故意错的 tripwire**（`5` / `false`）。
//   · 修前（读点手抄缺省）⇒ 读到的就是 tripwire ⇒ 下面的断言 `n !== onDisk.entries.n.default` 红；
//   · 修后（读点走 `settingDefault(SPEC, key, …)`）⇒ 读到 schema 的 `10` / `true` ⇒ 绿。
// ★ 这就是"红在断言、不是红在缺 export"的用意：红相本文件**不** import `settingDefault`；
//   修好后读点改成 `settingDefault(SPEC, key, TRIPWIRE_*)`，断言仍不动 ⇒ 同一对断言由红转绿。
//
// ★ 对照面只有一处：`settings.schema`（宿主在 `initFromFiles` 之后、`startAll` 之前写入，
//   页面也读它）。⛔ 不断言宿主 JS 归一器的内部形状 —— 那是宿主实现，会变。
import { boolSetting, intSetting, settingDefault } from "../../scripts/plugins/settings.ts";

const DOMAIN = "test.settings-default";

// ★ tripwire：故意 ≠ schema default（10 / true）。读点若还手抄缺省，就会读到它们。
const TRIPWIRE_N = 5;
const TRIPWIRE_B = false;

const SPEC = {
    domain: DOMAIN,
    owner: "settings-default",
    title: "Settings default",
    live: "run",
    entries: {
        n: { type: "number", label: "n", default: 10 },
        b: { type: "bool", label: "b", default: true },
    },
};

registerPlugin({
    name: "settings-default",
    settings: SPEC,
    start(ctx) {
        if (ctx.config === undefined || ctx.config === null || ctx.config.available !== true) {
            ctx.fail("settings-default", "config.unavailable");
            return;
        }
        // 盘上 schema 的读回路径（C++ 侧同时断言它真的落盘了，否则这里的对照是空转）。
        const schema = ctx.config.domain("settings.schema").all();
        const declared = schema === undefined || schema === null ? undefined : schema[DOMAIN];
        if (declared === undefined || declared === null) {
            ctx.fail("settings-default", "schema.domain-missing");
            return;
        }
        const entries = declared.entries;
        if (entries === undefined || entries === null) {
            ctx.fail("settings-default", "schema.entries-missing");
            return;
        }
        const declaredN = entries.n;
        const declaredB = entries.b;
        if (declaredN === undefined || declaredB === undefined) {
            ctx.fail("settings-default", "schema.entry-missing");
            return;
        }
        // 本域没有任何存值 ⇒ 读点应该拿到 schema 的 default（而不是手里那份 tripwire）。
        const domain = ctx.config.domain(DOMAIN);
        const n = intSetting(ctx, domain, "n", settingDefault(SPEC, "n", TRIPWIRE_N));
        const b = boolSetting(ctx, domain, "b", settingDefault(SPEC, "b", TRIPWIRE_B));
        const wantN = declaredN.default;
        const wantB = declaredB.default;
        if (n !== wantN || b !== wantB) {
            ctx.fail(
                "settings-default",
                `n=${String(n)} want=${String(wantN)} b=${String(b)} want=${String(wantB)}`,
            );
            return;
        }
        ctx.finish(0);
    },
});
