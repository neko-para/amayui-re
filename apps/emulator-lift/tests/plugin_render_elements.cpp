// emulator-lift · **JS 面：game.render / game.draws**（CTest `plugin/render-elements` /
// `plugin/render-elements-lifecycle`）
//
// ★ 判据（红了意味着什么）：
//   ① `plugin/render-elements`：`RenderCtx` 仍**四成员**（`config,draw,game,ui`）；`game.render` /
//      `game.draws` 是方法；查询过滤（kind / key / pos / presented / visible / limit）与
//      `includeFacts` / facts 回填的形状正确。
//   ② `plugin/render-elements-lifecycle`：`stale`（本 Present 没 facts）保留上一次 present；
//      `epoch`（0x1f6）变 ⇒ elements 清空；没 fact 的元素仍在 elements 里但**缺 `present` 键**。
//   ③ `plugin/render-elements-no-source`：`readings.render == nullptr` ⇒ 两个方法都 `undefined`
//      （⛔ 不编空数组）。
//
// ★ 夹具形状：真 QuickJS 运行时 + 真 `RenderElementSource`（但不装窗口 / 不读 guest / 不跑 AOT）。
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "ui/element.h"      // UiBuilder
#include "ui/plugin.h"        // makeQuickJsPlugin（生产装载路径）
#include "ui/script.h"
#include "win32-obj/render_element_source.h"

namespace {

using lift::RenderElementSource;
using lift::ui::UiFrameReadings;
using lift::ui::UiRenderElement;
using lift::ui::UiRenderGeometry;
using lift::ui::UiRenderRect;

std::string g_error;

bool emit(RenderElementSource& src, std::uint32_t opcode, std::vector<std::uint32_t> ops,
          std::uint32_t ok) {
    return src.applyOpcode(opcode, ops, ok, 0x11u, "DRAWOBJ.BIN", 0xBA8u);
}

// 真 QJS 跑一段 `render` 脚本（脚本内部用 throw 表达失败）。
bool runRenderScript(const std::string& source, const UiFrameReadings& readings) {
    std::string err;
    lift::ui::PluginLoadOptions opts;
    opts.origin = "builtin:render-elements-test";
    std::unique_ptr<lift::ui::PluginScript> script = lift::ui::makeQuickJsPlugin(source, opts, &err);
    if (script == nullptr) {
        g_error = "load: " + err;
        return false;
    }
    lift::ui::UiBuilder builder;
    const bool ok = script->render(builder, readings, &err);
    if (!ok) g_error = "render: " + err;
    script->shutdown();
    return ok;
}

RenderElementSource::TexturePart part(std::uint32_t serial, std::uint32_t w, std::uint32_t h) {
    RenderElementSource::TexturePart p;
    p.serial = serial;
    p.width = w;
    p.height = h;
    return p;
}

lift::ui::UiRenderFact fact(std::uint32_t serial, int x, int y, int w, int h, int sx, int sy,
                            std::uint32_t order) {
    lift::ui::UiRenderFact f;
    f.kind = lift::ui::UiRenderKind::Sprite;
    f.texture_serial = serial;
    f.screen = UiRenderRect{x, y, w, h};
    f.src_x = sx;
    f.src_y = sy;
    f.src_w = 100;
    f.src_h = 100;
    f.visible = true;
    f.draw_order = order;
    return f;
}

const char* kShapeScript = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        const keys = Object.keys(ctx).sort().join(",");
        if (keys !== "config,draw,game,ui") throw new Error("keys:" + keys);
        if (typeof ctx.game.render !== "function") throw new Error("missing:game.render");
        if (typeof ctx.game.draws !== "function") throw new Error("missing:game.draws");

        const all = ctx.game.render();
        if (!all || !all.ok) throw new Error("render:no-snapshot");
        if (all.elements.length !== 3) throw new Error("render:elements:" + all.elements.length);
        for (const el of all.elements) {
            if (typeof el.key !== "number") throw new Error("el.key");
            if (el.table !== "draw-item") throw new Error("el.table:" + el.table);
            if (el.kind !== "sprite") throw new Error("el.kind:" + el.kind);
            if (el.opcode !== 0x1fb) throw new Error("el.opcode:" + el.opcode);
            if (el.script !== "DRAWOBJ.BIN") throw new Error("el.script:" + el.script);
            if (el.pos !== 0x0BA8) throw new Error("el.pos:" + el.pos);
            if (typeof el.epoch !== "number") throw new Error("el.epoch");
        }
        let a, b, c;
        for (const el of all.elements) {
            if (el.key === 0x3A9C) a = el;
            if (el.key === 0x3A9D) b = el;
            if (el.key === 0x3A9E) c = el;
        }
        if (!a || !b || !c) throw new Error("render:missing-key");
        if (!a.present || a.present.screen.x !== 10 || a.present.screen.w !== 101) {
            throw new Error("render:present-a");
        }
        if (a.join !== "ordered") throw new Error("render:join-a:" + a.join);
        if (a.present.srcDeltaX !== 100) throw new Error("render:srcDelta:" + a.present.srcDeltaX);
        if (!b.present || b.present.screen.x !== 500) throw new Error("render:present-b");
        if (c.present !== undefined) throw new Error("render:c-present");
        if (c.join !== "none") throw new Error("render:c-join:" + c.join);

        if (ctx.game.render({ kind: "sprite" }).elements.length !== 3) throw new Error("q:kind-sprite");
        if (ctx.game.render({ kind: "mesh" }).elements.length !== 0) throw new Error("q:kind-mesh");
        if (ctx.game.render({ kind: ["mesh", "text"] }).elements.length !== 0) throw new Error("q:kind-arr");
        if (ctx.game.render({ key: 0x3A9C }).elements.length !== 1) throw new Error("q:key");
        if (ctx.game.render({ pos: 0x0BA8 }).elements.length !== 3) throw new Error("q:pos");
        if (ctx.game.render({ pos: 0x0BA9 }).elements.length !== 0) throw new Error("q:pos-no");
        if (ctx.game.render({ script: "FIELD.BIN" }).elements.length !== 0) throw new Error("q:script-no");
        if (ctx.game.render({ presented: true }).elements.length !== 2) throw new Error("q:presented");
        if (ctx.game.render({ presented: false }).elements.length !== 1) throw new Error("q:not-presented");
        if (ctx.game.render({ visible: true }).elements.length !== 2) throw new Error("q:visible");
        if (ctx.game.render({ limit: 1 }).elements.length !== 1) throw new Error("q:limit");
        const withFacts = ctx.game.render({ includeFacts: true });
        if (!withFacts.facts || withFacts.facts.length !== 2) throw new Error("q:facts");
        for (const f of withFacts.facts) {
            if (typeof f.texture !== "number") throw new Error("fact:texture");
            if (typeof f.elementKey !== "number") throw new Error("fact:elementKey");
            if (f.textureId !== 105) throw new Error("fact:textureId:" + f.textureId);
        }
        const draws = ctx.game.draws();
        if (!draws || !draws.facts || draws.facts.length !== 2) throw new Error("draws:facts");
        if (draws.stale !== false) throw new Error("draws:stale");
        if (draws.drawSerial !== 1) throw new Error("draws:drawSerial:" + draws.drawSerial);
        let threw = false;
        try { ctx.game.render({ kind: "nope" }); } catch (e) { threw = true; }
        if (!threw) throw new Error("q:bad-kind-accepted");
        return undefined;
    },
};
registerPlugin(plugin);
)JS";

void caseShape() {
    lift_test::g_current_case = "plugin/render-elements";
    RenderElementSource src;
    src.install();
    LIFT_CHECK(src.installed());
    src.bindTexture(105u, true, 2u, 7u);
    // page 1000 ⇒ 每条 fact 都算"一块"（本用例要的是 ordered 配对，不是分块覆盖）。
    src.noteTextureCreated(part(11u, 1000u, 1000u));
    src.noteTextureCreated(part(12u, 1000u, 1000u));
    src.closeTextureWindow();
    // 两条同纹理元素（ordered join）+ 一条没有 fact 的元素。
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Cu, 105u, 0u, 0u, 100u, 100u, 0u, 0u}, 0xFFu));
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Du, 105u, 0u, 0u, 100u, 100u, 0u, 0u}, 0xFFu));
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Eu, 106u, 0u, 0u, 100u, 100u, 0u, 0u}, 0xFFu));
    src.noteSpriteFact(fact(11u, 10, 10, 101, 101, 100, 0, 0));
    src.noteSpriteFact(fact(12u, 500, 10, 101, 101, 0, 0, 1));
    src.beginFrame(9, UiRenderGeometry{}, "FIELD.BIN");

    UiFrameReadings readings;
    readings.frame = 9;
    readings.render = &src;
    g_error.clear();
    const bool ok = runRenderScript(kShapeScript, readings);
    if (!ok) std::fprintf(stderr, "  script error: %s\n", g_error.c_str());
    LIFT_CHECK(ok);

    // 无源 ⇒ 两个方法都 undefined（不编空数组）。
    lift_test::g_current_case = "plugin/render-elements-no-source";
    const char* noSource = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        if (ctx.game.render() !== undefined) throw new Error("render!=undefined");
        if (ctx.game.draws() !== undefined) throw new Error("draws!=undefined");
        if (typeof ctx.game.render !== "function") throw new Error("missing:game.render");
        return undefined;
    },
};
registerPlugin(plugin);
)JS";
    UiFrameReadings empty;
    empty.frame = 9;
    empty.render = nullptr;
    g_error.clear();
    const bool ok2 = runRenderScript(noSource, empty);
    if (!ok2) std::fprintf(stderr, "  script error: %s\n", g_error.c_str());
    LIFT_CHECK(ok2);
    src.uninstall();
}

const char* kNormalScript = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        const snap = ctx.game.render({ includeUnmatched: true });
        if (!snap) throw new Error("no-snapshot");
        if (snap.stale !== false) throw new Error("stale-expected-false");
        if (snap.epoch !== 0) throw new Error("epoch:" + snap.epoch);
        if (snap.elements.length !== 1) throw new Error("elements:" + snap.elements.length);
        const el = snap.elements[0];
        if (el.key !== 0x3A9C) throw new Error("key:" + el.key);
        if (!el.present) throw new Error("present-missing");
        if (el.present.visible !== true) throw new Error("visible");
        if (el.present.parts.length !== 1) throw new Error("parts:" + el.present.parts.length);
        if (snap.drawSerial !== 1) throw new Error("drawSerial:" + snap.drawSerial);
        return undefined;
    },
};
registerPlugin(plugin);
)JS";

const char* kStaleScript = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        const snap = ctx.game.render();
        if (!snap) throw new Error("no-snapshot");
        if (snap.stale !== true) throw new Error("stale-expected-true");
        if (snap.drawSerial !== 1) throw new Error("drawSerial:" + snap.drawSerial);
        if (snap.elements.length !== 1) throw new Error("elements:" + snap.elements.length);
        const el = snap.elements[0];
        if (!el.present) throw new Error("present-not-retained");
        if (el.seenFrame !== 10) throw new Error("seenFrame:" + el.seenFrame);
        if (el.present.screen.x !== 640) throw new Error("screen.x:" + el.present.screen.x);
        return undefined;
    },
};
registerPlugin(plugin);
)JS";

const char* kEpochScript = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        const snap = ctx.game.render();
        if (!snap) throw new Error("no-snapshot");
        if (snap.epoch !== 1) throw new Error("epoch:" + snap.epoch);
        if (snap.elements.length !== 0) throw new Error("elements:" + snap.elements.length);
        if (snap.stale !== true) throw new Error("stale:" + snap.stale);
        return undefined;
    },
};
registerPlugin(plugin);
)JS";

const char* kNoPresentScript = R"JS(
const plugin = {
    name: "render-elements",
    render(ctx) {
        const snap = ctx.game.render();
        if (!snap) throw new Error("no-snapshot");
        if (snap.elements.length !== 1) throw new Error("elements:" + snap.elements.length);
        const el = snap.elements[0];
        if (el.present !== undefined) throw new Error("present-should-be-missing");
        if (el.join !== "none") throw new Error("join:" + el.join);
        if (el.seenFrame !== 0) throw new Error("seenFrame:" + el.seenFrame);
        return undefined;
    },
};
registerPlugin(plugin);
)JS";

void runLifecycle(const char* script, RenderElementSource& src, std::uint64_t frame) {
    UiFrameReadings readings;
    readings.frame = frame;
    readings.render = &src;
    g_error.clear();
    const bool ok = runRenderScript(script, readings);
    if (!ok) std::fprintf(stderr, "  script error: %s\n", g_error.c_str());
    LIFT_CHECK(ok);
}

void caseLifecycle() {
    lift_test::g_current_case = "plugin/render-elements-lifecycle";
    RenderElementSource src;
    src.install();
    src.bindTexture(105u, true, 2u, 7u);
    src.noteTextureCreated(part(11u, 128u, 100u));
    src.closeTextureWindow();
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Cu, 105u, 0u, 0u, 100u, 100u, 0u, 0u}, 0xFFu));
    src.noteSpriteFact(fact(11u, 640, 360, 101, 101, 0, 0, 0));
    src.beginFrame(10, UiRenderGeometry{}, "FIELD.BIN");
    runLifecycle(kNormalScript, src, 10);

    // 本 Present 没有新 facts ⇒ stale=true；元素保留上一次 present / seenFrame。
    src.beginFrame(11, UiRenderGeometry{}, "FIELD.BIN");
    runLifecycle(kStaleScript, src, 11);

    // 0x1f6 ⇒ 清元素 + epoch++；纹理索引不动。
    LIFT_CHECK(emit(src, 0x1f6u, {}, 0u));
    src.beginFrame(12, UiRenderGeometry{}, "FIELD.BIN");
    runLifecycle(kEpochScript, src, 12);

    // 重新 emit、但没有 fact ⇒ 元素在、缺 present、join=none。
    LIFT_CHECK(emit(src, 0x1fbu, {0x3A9Cu, 105u, 0u, 0u, 100u, 100u, 0u, 0u}, 0xFFu));
    src.beginFrame(13, UiRenderGeometry{}, "FIELD.BIN");
    runLifecycle(kNoPresentScript, src, 13);
    src.uninstall();
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--lifecycle") {
            caseLifecycle();
            return lift_test::finish("plugin/render-elements-lifecycle");
        }
    }
    caseShape();
    return lift_test::finish("plugin/render-elements");
}
