// scripts/plugins/adv-jp-hover.ts —— 用户面插件：hover ADV 区域时用**不透明叠层**显示该页的**日文原文**
//
// 是什么
//   · 中文资源（已汉化 BIN）+ Amayui CN 照常显示；玩家把鼠标移到 ADV 文本区时，上面盖一块不透明
//     矩形，用**第二主 face**（`--jp-font`，建议 Sarasa Gothic）画该页的日文原文。
//   · 文本身份 = **指令 site**（`show-text` / `display-furigana` / `end-text-line`），
//     ⛔ 不做文本反查（字体 cmap 非双射、日↔中非双射；见 `.tmp/plugin-adv-overlay/research.md` §C.0）。
//   · 日文来自宿主预加载的 ADV 索引（`--overlay-index <dir>`，由 `tools/adv-overlay-index.mjs`
//     从基线 BIN + `data/translations/patch.json` 生成；索引**不在插件里**）。
//
// 订阅（任意脚本：`{opcode}` 形态，⛔ 不写死脚本名）
//   · `show-text` = 110、`display-furigana` = 406、`end-text-line` = 111（十进制写死是因为
//     `tools/test/script-map.test.mjs` 禁止插件里出现裸十六进制字面量，见该守卫的"怎么加一条新位置"）。
//   · 回调里 `ctx.patch.lookup(tick.now.script, tick.now.pos)`：命中且 `(script,groupId)` 变了才
//     `ctx.patch.group(...)` 取一页（同一页的多条指令 = 同一个 group ⇒ 只取一次）。取到的 group 存
//     模块级变量给 `render` 用（`ctx.patch` 只在 RunCtx，RenderCtx 里没有）。
//   · `ctx.patch.available === false`（没给 `--overlay-index` / 索引坏）⇒ `log.warn` **一次**并
//     **不装订阅**：插件静默不显示，不崩。
//
// 画法（`render(rctx)` 是唯一绘制口）
//   · 矩形先看 `--plugin-param advRect=x,y,w,h`（诊断覆盖），否则看配置域 `adv` 的 `x` / `y` / `w` / `h`
//     （`<--appdata>/plugin-config.json` 的 `domains.adv`），都没有就用 `{x:250,y:280,w:800,h:200}`。
//     ★ 层 3–7 是 800×720 @ x=250、层 8 是 1280×720（`SYSTEM4.BIN` 的 `i070`）⇒ 跨场景要调配置。
//   · `rctx.game.mouse()` 在 1280×720 参考系里命中矩形才画；没有鼠标读数 ⇒ 不画（⛔ 不编 0）。
//   · 不透明底 = `draw.rect(...,{fill:"#101014"})`；正文 = `draw.text(...,{size,font:"jp",fill:"#f0f0f0"})`。
//   · `group.japanese` 是**页内的 show-text 片段**：先 `join("")` 成整页文本（并滤掉引擎私有区 /
//     控制码位 —— 索引里有 U+E000…U+E003 这类排版控制符，Sarasa 无字形会变豆腐块），再按矩形可用宽度
//     **逐字折行**（用 `draw.measure(ch,{size,font:"jp"})` 的 advance 累加；宿主 measure 的宽度就是
//     逐字 advance 之和）。超出矩形高度的行不画。
//   · `furigana` **暂不画**（仍留在 group 里；ruby 排版 / 逐行框 / backlog 都见文件尾「未做」）。
//   · 空 `japanese` ⇒ 整块不画（不是"索引坏了"，只是这页只有 site、没有字面量）。
//
// ★ `advHover=1`（`--plugin-param advHover=1`）= **诊断口 / 截图口**：跳过鼠标命中检查、每帧都画。
//   只为 CTest / 真 exe 截图取证；⛔ 不是玩家开关，正常用法是真实鼠标 hover（一帧延迟可接受）。
//
// 用法（cwd = apps/emulator-lift；用户面发行插件，与 `field-point-visible` 同级）
//   ./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//     --game-dir ../../links/install --appdata <本树 .tmp 下的私有 appdata> \
//     --present window --plugin adv-jp-hover \
//     --overlay-index ../../dist/adv-overlay \
//     --jp-font E:\Projects\amayui-re\corpus\assets\fonts\SarasaGothicSC\SarasaGothicSC-Regular.ttf
//   ★ 玩家自己读档进 ADV（本插件不读档、不点鼠标、不写盘、不 finish；Run 靠 `ctx.at` 常驻）。
//   ★ 设置：`{"version":1,"domains":{"adv":{"x":250,"y":280,"w":800,"h":200}}}`
//     （`x`/`y`/`w`/`h` 都是数字；`w`/`h` 必须 > 0；缺一个就回退该键的缺省）。
//
// 未做（父级已知并接受）：振り仮名（`furigana` 未画）、逐行精确矩形（P3 宿主面）、backlog / 读档
//   重放兜底（`0x20a` / `0x1ce` 未证）、人名/说话人（不在三条指令里）、系统日文字体 fallback。
//
// ★ 类型面：`export default { start, render } satisfies PluginModule`；只用 E1 可擦语法
//   （interface / type / 注解 / satisfies；⛔ enum / namespace / 构造参数属性）。

import type { ConfigDomain, PatchGroup, PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

/** `show-text`（spec 62 的 ADV 主正文；一个视觉行一条）。 */
const SHOW_TEXT_OPCODE = 110;
/** `display-furigana`（同一页的振り仮名；MVP 不画，但它的 site 仍要触发取页）。 */
const DISPLAY_FURIGANA_OPCODE = 406;
/** `end-text-line`（行结束；一页里有很多条）。 */
const END_TEXT_LINE_OPCODE = 111;

/** 三条指令的任意脚本订阅（`{opcode}` 形态 ⇒ 不写死脚本名）。 */
const ADV_TEXT_OPCODES: readonly number[] = [
    SHOW_TEXT_OPCODE,
    DISPLAY_FURIGANA_OPCODE,
    END_TEXT_LINE_OPCODE,
];

/** 配置域名（`<--appdata>/plugin-config.json` 的 `domains.adv`）。 */
const CONFIG_DOMAIN = "adv";

/** 缺省 ADV 文本区（1280×720 参考系；层 8 = 1280×720，层 3–7 = 800×720 @ x=250）。 */
const DEFAULT_RECT_X = 250;
const DEFAULT_RECT_Y = 280;
const DEFAULT_RECT_W = 800;
const DEFAULT_RECT_H = 200;

/** 叠层内边距 / 字号 / 行距（px；1280×720 参考系）。 */
const PAD = 16;
const FONT_SIZE = 24;
const LINE_GAP = 6;

/** 不透明底与日文字色。 */
const BACKGROUND_FILL = "#101014";
const TEXT_FILL = "#f0f0f0";

// 索引里的日文字面量含**引擎私有区码位**（实测全量 968,134 字里 U+E000 20,225 / U+E001 527 /
// U+E002 7 / U+E003 527；它们成对出现在词后 / 标点前，是排版控制符，不是可读文字）。
// Sarasa 没有这些码位的字形 ⇒ 直接画会变成豆腐块。MVP 在**显示**时滤掉（⛔ 不改索引 / 语料）。
// 下面用十进制写死（`tools/test/script-map.test.mjs` 禁止插件里出现裸十六进制字面量）。
const PUA_START = 57344; // U+E000
const PUA_END = 63743; // U+F8FF
const C0_END = 31; // U+001F
const DEL = 127; // U+007F
const C1_START = 128; // U+0080
const C1_END = 159; // U+009F

/** 一帧的矩形（1280×720 参考系）。 */
interface Rect {
    readonly x: number;
    readonly y: number;
    readonly w: number;
    readonly h: number;
}

/** 当前页（`ctx.patch.group` 的结果；只在 group 变化时更新，给 render 共享）。 */
let group: PatchGroup | undefined;
/** 当前 group 属于哪个脚本（脚本变化也要重新取 ⇒ 语言 / 索引按脚本分开）。 */
let groupScript = "";
/** 当前 group id（初值 -1：宿主 group id 从 0 起）。 */
let groupId = -1;

/** `advHover=1` 诊断口（跳过鼠标检查）。 */
let forceHover = false;
/** `advRect=x,y,w,h` 诊断覆盖（优先于配置域）。 */
let rectOverride: Rect | undefined;

/** 已经 warn 过的键（⛔ 不刷屏；`log` 每帧可用，但同一句只说一次）。 */
const warned: Record<string, boolean> = {};
/** 首帧叠层只打一行读数（证明真的画过；⛔ 不每帧刷）。 */
let loggedFirstDraw = false;

/**
 * 只警告一次（键 = 文案里的稳定标识）。
 *
 * @param key 去重键。
 * @param message 文案。
 */
function warnOnce(key: string, message: string): void {
    if (warned[key] === true) return;
    warned[key] = true;
    log.warn(message);
}

/**
 * 读一个矩形字段：有限数字才收，否则 `fallback`。
 *
 * @param domain 配置域（不可用 = null）。
 * @param key `x` / `y` / `w` / `h`。
 * @param fallback 缺省值。
 */
function rectField(domain: ConfigDomain | null, key: string, fallback: number): number {
    if (domain === null) return fallback;
    const raw = domain.get(key, fallback);
    if (typeof raw !== "number" || !Number.isFinite(raw)) {
        warnOnce("cfg:" + key, `adv-jp-hover: config adv.${key} 需要有限数字（收到 ${String(raw)}）⇒ 用缺省 ${fallback}`);
        return fallback;
    }
    return raw;
}

/**
 * 本帧的矩形：`advRect` 参数 > 配置域 `adv` > 缺省。
 *
 * @param config RenderCtx 的配置面。
 */
function resolveRect(config: RenderCtx["config"]): Rect {
    if (rectOverride !== undefined) return rectOverride;
    const domain = config.available === true ? config.domain(CONFIG_DOMAIN) : null;
    const rect: Rect = {
        x: rectField(domain, "x", DEFAULT_RECT_X),
        y: rectField(domain, "y", DEFAULT_RECT_Y),
        w: rectField(domain, "w", DEFAULT_RECT_W),
        h: rectField(domain, "h", DEFAULT_RECT_H),
    };
    if (rect.w <= 0 || rect.h <= 0) {
        warnOnce("cfg:size", `adv-jp-hover: config adv.w/h 必须 > 0（收到 ${rect.w}x${rect.h}）⇒ 用缺省矩形`);
        return { x: DEFAULT_RECT_X, y: DEFAULT_RECT_Y, w: DEFAULT_RECT_W, h: DEFAULT_RECT_H };
    }
    return rect;
}

/**
 * 解析 `advRect=x,y,w,h`（诊断口）。非法 ⇒ 一行 warn 并忽略（不打死 Run）。
 *
 * @param raw `ctx.params.advRect` 的原值。
 */
function parseRectParam(raw: string | undefined): Rect | undefined {
    if (raw === undefined || raw.trim() === "") return undefined;
    const parts = raw.split(",");
    if (parts.length !== 4) {
        warnOnce("param:advRect", `adv-jp-hover: advRect 需要 x,y,w,h（收到 \`${raw}\`）⇒ 忽略`);
        return undefined;
    }
    const values: number[] = [];
    for (const part of parts) {
        const value = Number(part.trim());
        if (!Number.isFinite(value)) {
            warnOnce("param:advRect", `adv-jp-hover: advRect 需要 4 个数字（收到 \`${raw}\`）⇒ 忽略`);
            return undefined;
        }
        values.push(value);
    }
    const x = values[0];
    const y = values[1];
    const w = values[2];
    const h = values[3];
    if (w === undefined || h === undefined || w <= 0 || h <= 0) {
        warnOnce("param:advRect", `adv-jp-hover: advRect 的 w/h 必须 > 0（收到 \`${raw}\`）⇒ 忽略`);
        return undefined;
    }
    return { x: x === undefined ? DEFAULT_RECT_X : x, y: y === undefined ? DEFAULT_RECT_Y : y, w, h };
}

/**
 * 鼠标是否在矩形内（1280×720 参考系；右/下边界是开区间）。
 *
 * @param rect 本帧矩形。
 * @param x 鼠标 x。
 * @param y 鼠标 y。
 */
function inside(rect: Rect, x: number, y: number): boolean {
    return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

/** 逐字 advance 缓存（键 = `size:char`；字体 / 字号在运行期是常量）。 */
const charWidths: Record<string, number> = {};

/**
 * 一个字符的 advance（`draw.measure` 的宽度就是逐字 advance 之和）。
 *
 * @param draw RenderCtx 的绘制面。
 * @param ch 一个 Unicode 码位（`for-of` 给的是码位）。
 * @param size 像素字号。
 */
function charWidth(draw: RenderCtx["draw"], ch: string, size: number): number {
    const key = String(size) + ":" + ch;
    const cached = charWidths[key];
    if (cached !== undefined) return cached;
    const measured = draw.measure(ch, { size, font: "jp" });
    const width = measured.width;
    charWidths[key] = width;
    return width;
}

/**
 * 整页日文按矩形可用宽度逐字折行（⛔ 不按字符数硬折：日文标点 / 假名 / 汉字宽度不等）。
 *
 * @param draw RenderCtx 的绘制面。
 * @param text 整页日文（`group.japanese.join("")`）。
 * @param maxWidth 可用宽度（矩形宽 - 2×PAD）。
 * @param size 像素字号。
 */
function wrapText(draw: RenderCtx["draw"], text: string, maxWidth: number, size: number): string[] {
    const lines: string[] = [];
    let line = "";
    let width = 0;
    for (const ch of text) {
        const advance = charWidth(draw, ch, size);
        if (line.length > 0 && width + advance > maxWidth) {
            lines.push(line);
            line = ch;
            width = advance;
        } else {
            line += ch;
            width += advance;
        }
    }
    if (line.length > 0) lines.push(line);
    return lines;
}

/**
 * 拼出**可显示**的整页日文：`japanese` 片段 `join("")`，滤掉引擎私有区 / 控制码位
 * （Sarasa 没有这些字形；见上面的常量注释）。
 *
 * @param fragments `group.japanese`。
 */
function displayText(fragments: readonly string[]): string {
    let out = "";
    for (const fragment of fragments) {
        for (const ch of fragment) {
            const cp = ch.codePointAt(0);
            if (cp === undefined) continue;
            if (cp >= PUA_START && cp <= PUA_END) continue;
            if (cp <= C0_END) continue;
            if (cp >= DEL && cp <= C1_END) continue;
            out += ch;
        }
    }
    return out;
}

/**
 * `start(ctx)`：只装三条 `ctx.at` 订阅（Run 侧）。
 *
 * @param ctx RunCtx（`ctx.patch` 只在这里有）。
 */
function start(ctx: RunCtx): void {
    const patch = ctx.patch;
    if (patch === undefined || patch === null || patch.available !== true) {
        const reason = patch !== undefined && patch !== null && typeof patch.reason === "string" ? `（${patch.reason}）` : "";
        warnOnce(
            "patch:unavailable",
            `adv-jp-hover: ctx.patch 不可用${reason}；需要 --overlay-index <dist/adv-overlay> ⇒ 不装订阅、不显示日文（不崩）`,
        );
        return;
    }

    forceHover = ctx.params["advHover"] === "1";
    rectOverride = parseRectParam(ctx.params["advRect"]);

    for (const opcode of ADV_TEXT_OPCODES) {
        ctx.at({ opcode }, (tick, next) => {
            const script = tick.now.script;
            const hit = patch.lookup(script, tick.now.pos);
            if (hit === undefined) {
                next();
                return;
            }
            // 同一页的多条指令 = 同一个 group；脚本换页时 group id 可能相同 ⇒ 脚本也参与判据。
            if (hit.groupId !== groupId || script !== groupScript) {
                const page = patch.group(script, hit.groupId);
                if (page !== undefined) {
                    group = page;
                    groupScript = script;
                    groupId = hit.groupId;
                    const first = group.japanese.length === 0 ? "(无字面量)" : displayText(group.japanese).slice(0, 24);
                    if (loggedFirstDraw) {
                        log.debug(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} first=${first}`);
                    } else {
                        log.info(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} first=${first}`);
                    }
                }
            }
            next();
        });
    }

    log.info(
        `adv-jp-hover: subscribed opcodes=${ADV_TEXT_OPCODES.length} hover=${forceHover ? "force(advHover=1)" : "mouse"} rect=${rectOverride === undefined ? "config/default" : "param"}`,
    );
}

/**
 * `render(rctx)`：hover 命中 / 诊断口强制 ⇒ 画不透明底 + 日文行。
 *
 * @param rctx RenderCtx（只有 draw / ui / config / game）。
 */
function render(rctx: RenderCtx): void {
    if (group === undefined || group.japanese.length === 0) return;
    // 脚本已经换走（例如回到 FIELD / TITLE）⇒ 不拿上一页的日文画在新场景上。
    // `game.script` 没有读数时是 `undefined`（⛔ 不编 0），那一档保持旧行为（照画）。
    const currentScript = rctx.game.script;
    if (currentScript !== undefined && currentScript !== groupScript) return;

    const rect = resolveRect(rctx.config);
    if (!forceHover) {
        const mouse = rctx.game.mouse();
        if (mouse === undefined || !inside(rect, mouse.x, mouse.y)) return;
    }

    const text = displayText(group.japanese);
    if (text.length === 0) return;

    rctx.draw.rect(rect.x, rect.y, rect.w, rect.h, { fill: BACKGROUND_FILL });

    const lineHeight = rctx.draw.measure("国", { size: FONT_SIZE, font: "jp" }).height + LINE_GAP;
    const maxWidth = rect.w - PAD * 2;
    const lines = wrapText(rctx.draw, text, maxWidth, FONT_SIZE);
    let y = rect.y + PAD;
    let drawn = 0;
    for (const line of lines) {
        if (y + lineHeight > rect.y + rect.h) break;
        rctx.draw.text(rect.x + PAD, y, line, { size: FONT_SIZE, font: "jp", fill: TEXT_FILL });
        y += lineHeight;
        drawn += 1;
    }

    if (!loggedFirstDraw) {
        loggedFirstDraw = true;
        log.info(
            `adv-jp-hover: first overlay frame=${rctx.game.frame} script=${groupScript} lines=${drawn}/${lines.length} text=${text.slice(0, 24)}`,
        );
    }
}

const plugin = { start, render } satisfies PluginModule;

export default plugin;
