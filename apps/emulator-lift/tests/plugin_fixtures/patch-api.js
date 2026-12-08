// B 片夹具 · `plugin/patch-api`
//
// 判据（红了意味着什么）：宿主注入的 `ctx.patch` 与 d.ts 的 `PatchApi` 不一致 ——
//   · 缺成员 / `available` 不是 bool / `lookup` / `group` 不是函数；
//   · 有索引时读不到夹具的 2 页 / 3 site（含 furigana、v2 的 `tokens` 行序、`japanese: []` 的空页）；
//   · 没索引（`ctx.params.probe = "patch-missing"`）时 `available !== false`、`lookup/group`
//     没有返回 `undefined`（⛔ 不崩、⛔ 不编造 group）；
//   · 参数类型错没有抛 TypeError。
//
// ★ 索引目录由 C++ 侧 `Fixture::load(..., patch_index_dir)` 在 `initFromFile` 之前 attach：
//   本夹具只读 `ctx.patch`，不知道路径（插件本来就不许拿路径）。
const plugin = {
    name: "patch-api",
    start(ctx) {
        const bad = [];
        if (!ctx.patch || typeof ctx.patch !== "object") {
            ctx.fail("patch-api", "missing:patch");
            return;
        }
        if (typeof ctx.patch.available !== "boolean") bad.push("patch.available:type");
        if (typeof ctx.patch.lookup !== "function") bad.push("missing:patch.lookup");
        if (typeof ctx.patch.group !== "function") bad.push("missing:patch.group");

        const expectIndex = ctx.params.probe === "patch-api";

        // 参数类型错一律 TypeError（与索引可用性无关）。
        const typeErrors = [
            ["lookup.script.empty", () => ctx.patch.lookup("", 100)],
            ["lookup.script.number", () => ctx.patch.lookup(7, 100)],
            ["lookup.script.null", () => ctx.patch.lookup(null, 100)],
            ["lookup.pos.negative", () => ctx.patch.lookup("TEST01.BIN", -1)],
            ["lookup.pos.fraction", () => ctx.patch.lookup("TEST01.BIN", 1.5)],
            ["lookup.pos.string", () => ctx.patch.lookup("TEST01.BIN", "100")],
            ["lookup.pos.overflow", () => ctx.patch.lookup("TEST01.BIN", 4294967296)],
            ["group.script.empty", () => ctx.patch.group("", 0)],
            ["group.script.number", () => ctx.patch.group(7, 0)],
            ["group.id.negative", () => ctx.patch.group("TEST01.BIN", -1)],
            ["group.id.fraction", () => ctx.patch.group("TEST01.BIN", 0.5)],
            ["group.id.overflow", () => ctx.patch.group("TEST01.BIN", 4294967296)],
        ];
        for (const [name, call] of typeErrors) {
            let threw = false;
            try {
                call();
            } catch (e) {
                threw = true;
                if (!e || e.name !== "TypeError") bad.push(name + ":wrong-error:" + String(e));
            }
            if (!threw) bad.push(name + ":accepted");
        }

        if (expectIndex) {
            if (ctx.patch.available !== true) {
                bad.push("available:false:" + String(ctx.patch.available));
            }
            if (typeof ctx.patch.reason !== "undefined") {
                bad.push("reason.present:" + String(ctx.patch.reason));
            }
            const hit = ctx.patch.lookup("TEST01.BIN", 100);
            if (!hit || hit.groupId !== 0 || hit.page !== 0) {
                bad.push("lookup.100:" + String(hit && hit.groupId) + "/" + String(hit && hit.page));
            }
            const hit2 = ctx.patch.lookup("TEST01.BIN", 200);
            if (!hit2 || hit2.groupId !== 1 || hit2.page !== 1) {
                bad.push("lookup.200:" + String(hit2 && hit2.groupId) + "/" + String(hit2 && hit2.page));
            }
            const page = ctx.patch.group("TEST01.BIN", 0);
            if (!page) {
                bad.push("group.0:undefined");
            } else {
                if (page.id !== 0) bad.push("group.0.id:" + String(page.id));
                if (!page.japanese || page.japanese.length !== 2) {
                    bad.push("group.0.japanese:" + String(page.japanese && page.japanese.length));
                } else {
                    if (page.japanese[0] !== "二つの世界が") bad.push("group.0.japanese[0]");
                    if (page.japanese[1] !== "して生まれた『") bad.push("group.0.japanese[1]");
                }
                if (!page.furigana || page.furigana.length !== 1) {
                    bad.push("group.0.furigana:" + String(page.furigana && page.furigana.length));
                } else if (page.furigana[0][0] !== "融合" || page.furigana[0][1] !== "ゆうごう") {
                    bad.push("group.0.furigana[0]");
                }
                // ★ schema v2/v3 主字段：按基线页内行序的 text / ruby / text / line。
                if (!page.tokens || page.tokens.length !== 4) {
                    bad.push("group.0.tokens:" + String(page.tokens && page.tokens.length));
                } else {
                    const [t0, t1, t2, t3] = page.tokens;
                    if (t0.kind !== "text" || t0.text !== "二つの世界が") bad.push("group.0.tokens[0]");
                    if (t1.kind !== "ruby" || t1.word !== "融合" || t1.reading !== "ゆうごう") {
                        bad.push("group.0.tokens[1]");
                    }
                    if (t2.kind !== "text" || t2.text !== "して生まれた『") bad.push("group.0.tokens[2]");
                    if (t3.kind !== "line") bad.push("group.0.tokens[3]");
                }
                if (!page.font) {
                    bad.push("group.0.font:missing");
                } else {
                    if (page.font.fontSize !== 30) bad.push("group.0.font.fontSize:" + String(page.font.fontSize));
                    if (page.font.rubySize !== 10) bad.push("group.0.font.rubySize:" + String(page.font.rubySize));
                    if (!page.font.mainColor || page.font.mainColor.kind !== "global" ||
                        page.font.mainColor.globalInt !== 1015931) {
                        bad.push("group.0.font.mainColor");
                    }
                    if (!page.font.subColor || page.font.subColor.kind !== "literal" ||
                        page.font.subColor.value !== 0) {
                        bad.push("group.0.font.subColor");
                    }
                }
                if (!page.sites || page.sites.length !== 3 ||
                    page.sites[0] !== 100 || page.sites[1] !== 108 || page.sites[2] !== 116) {
                    bad.push("group.0.sites:" + String(page.sites && page.sites.length));
                }
            }
            const empty = ctx.patch.group("TEST01.BIN", 1);
            if (!empty) {
                bad.push("group.1:undefined");
            } else {
                if (empty.japanese.length !== 0) bad.push("group.1.japanese:" + String(empty.japanese.length));
                if (empty.furigana.length !== 0) bad.push("group.1.furigana:" + String(empty.furigana.length));
                if (!empty.tokens || empty.tokens.length !== 1 || empty.tokens[0].kind !== "line") {
                    bad.push("group.1.tokens:" + String(empty.tokens && empty.tokens.length));
                }
                if (!empty.font || empty.font.fontSize !== 24 || empty.font.rubySize !== 8) {
                    bad.push("group.1.font");
                }
                if (empty.sites.length !== 1 || empty.sites[0] !== 200) {
                    bad.push("group.1.sites:" + String(empty.sites.length));
                }
            }
            if (typeof ctx.patch.lookup("TEST01.BIN", 999) !== "undefined") bad.push("lookup.miss");
            if (typeof ctx.patch.lookup("OTHER.BIN", 100) !== "undefined") bad.push("lookup.other-script");
            if (typeof ctx.patch.group("TEST01.BIN", 99) !== "undefined") bad.push("group.out-of-range");
        } else {
            if (ctx.patch.available !== false) {
                bad.push("available:not-false:" + String(ctx.patch.available));
            }
            if (typeof ctx.patch.lookup("TEST01.BIN", 100) !== "undefined") {
                bad.push("lookup.unavailable:not-undefined");
            }
            if (typeof ctx.patch.group("TEST01.BIN", 0) !== "undefined") {
                bad.push("group.unavailable:not-undefined");
            }
        }

        if (bad.length !== 0) {
            ctx.fail("patch-api", bad.join(","));
        } else {
            ctx.finish(0, expectIndex ? "patch ok" : "patch unavailable ok");
        }
    },
};

registerPlugin(plugin);
