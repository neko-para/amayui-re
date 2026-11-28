// scripts/plugins/adv-jp-hover.ts —— 用户面插件：hover ADV 区域时用**不透明叠层**显示该页的**日文原文**
//
// 是什么
//   · 中文资源（已汉化 BIN）+ Amayui CN 照常显示；玩家把鼠标移到 ADV 文本区时，上面盖一块不透明
//     矩形，用**标准字体**（`--std-font`；缺省自动找 Sarasa Gothic SC / 系统中日字体）画该页的
//     日文原文。Amayui CN 只服务游戏正文，不参与这块叠层。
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
//   · 不透明底 = `draw.rect(...,{fill:"#101014"})`；正文 = `draw.text(...,{size,fill:"#f0f0f0"})`
//     （不写 `font` ⇒ 缺省 = 标准 face `Std`；`font:"host"` 才是 Amayui CN）。
//   · `group.tokens` 是**按基线页内行序**的片段（索引 schema v2）：`text` 直接追加、`ruby` 追加
//     **主词**（`advRuby=1` 时再追加 `（よみ）`）⇒ 拼回整页日文。⛔ 不再 `group.japanese.join("")`：
//     那会把 `display-furigana` 的主词（`融合` / `ディル＝リフィーナ` / `三神戦争` …）整段丢掉。
//     `japanese` / `furigana` 仍留在 group 里（兼容 / deprecated），本插件不拿它渲染。
//   · PUA / C0/C1 仍逐字过滤（索引里有 U+E000…U+E003 这类排版控制符，Sarasa 无字形会变豆腐块），
//     再按矩形可用宽度**按字符类折行**：全角（CJK / 假名 / 全角标点）= `FONT_SIZE`、半角
//     （ASCII / 半角片假名）= `FONT_SIZE/2`；两类宽度在字号变化时用至多 2 次 `draw.measure`
//     （`国` / `A`）取，之后按字号缓存 ⇒ ⛔ 不再逐字 measure。★ 为什么：一页 60+ 个不重复字符
//     逐字 measure 会打爆宿主 20 ms render 预算，宿主随后**永久关掉**该插件 render
//     （症状 = 只有第一页可用、hover 不再刷新、切页后再也不出现）。
//   · 折行结果按 `(script, groupId, ruby, 矩形可用宽, size)` **缓存**：同一页每帧只
//     `draw.rect` + N 次 `draw.text`（换页 / 改矩形 / 改 ruby 才重折）。超出矩形高度的行不画。
//   · 空 `tokens` ⇒ 整块不画（不是"索引坏了"，只是这页只有 site、没有字面量）。
//
// ★ `advHover=1`（`--plugin-param advHover=1`）= **诊断口 / 截图口**：跳过鼠标命中检查、每帧都画。
//   只为 CTest / 真 exe 截图取证；⛔ 不是玩家开关，正常用法是真实鼠标 hover（一帧延迟可接受）。
// ★ `advRuby=0|1`（`--plugin-param advRuby=1`，优先）或配置域 `adv.ruby`（number `0`/`1`；缺省 `0`）：
//   `1` = ruby 片段画成 `主词（よみ）`（同字号）；`0`（缺省）= 只画主词。诊断口不是玩家开关。
//
// 用法（cwd = apps/emulator-lift；用户面发行插件，与 `field-point-visible` 同级）
//   ./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//     --game-dir ../../links/install --appdata <本树 .tmp 下的私有 appdata> \
//     --present window --plugin adv-jp-hover \
//     --overlay-index ../../dist/adv-overlay \
//     --std-font E:\Projects\amayui-re\corpus\assets\fonts\SarasaGothicSC\SarasaGothicSC-Regular.ttf
//   ★ dev 构建通常**不用给** `--std-font`：`LIFT_STD_FONT_PATH` 已指向同一份 Sarasa；
//     `--jp-font` 仍是这个参数的别名（旧脚本不坏）。
//   ★ 玩家自己读档进 ADV（本插件不读档、不点鼠标、不写盘、不 finish；Run 靠 `ctx.at` 常驻）。
//   ★ 设置：`{"version":1,"domains":{"adv":{"x":250,"y":280,"w":800,"h":200,"ruby":0}}}`
//     （`x`/`y`/`w`/`h` / `ruby` 都是数字；`w`/`h` 必须 > 0；缺一个就回退该键的缺省）。
//
// 未做（父级已知并接受）：真正的 ruby 排版（注音小字挂在主词上方 / 侧注；当前 `advRuby=1` 只是
//   同字号 `（よみ）` 内联）、逐行精确矩形（P3 宿主面）、backlog / 读档重放兜底（`0x20a` / `0x1ce` 未证）、
//   人名/说话人（不在三条指令里）、系统日文字体 fallback。
//
// ★ 类型面：顶层 `registerPlugin({ name, start, render })`；只用 E1 可擦语法
//   （interface / type / 注解 / satisfies；⛔ enum / namespace / 构造参数属性）。

import type { ConfigDomain, PatchGroup, PatchToken, PluginModule, RenderCtx, RunCtx } from "@amayui/lift-plugin";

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
/** `advRuby=0|1` 诊断覆盖（`undefined` = 每帧读配置域 `adv.ruby`）。 */
let rubyOverride: boolean | undefined;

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
 * 解析 `advRuby=0|1`（诊断 / 配置覆盖）。`undefined` = 不覆盖（render 读配置域）。
 * 非法值 ⇒ 一行 warn 并忽略（不打死 Run）。
 *
 * @param raw `ctx.params.advRuby` 的原值。
 */
function parseRubyParam(raw: string | undefined): boolean | undefined {
    if (raw === undefined || raw.trim() === "") return undefined;
    const value = raw.trim();
    if (value === "1" || value === "true") return true;
    if (value === "0" || value === "false") return false;
    warnOnce("param:advRuby", `adv-jp-hover: advRuby 需要 0 或 1（收到 \`${raw}\`）⇒ 忽略，用配置 / 缺省`);
    return undefined;
}

/**
 * 本帧是否画 `（よみ）`：`advRuby` 参数 > 配置域 `adv.ruby`（number 0/1）> 缺省 `false`（只画主词）。
 *
 * @param config RenderCtx 的配置面。
 */
function resolveRuby(config: RenderCtx["config"]): boolean {
    if (rubyOverride !== undefined) return rubyOverride;
    if (config.available !== true) return false;
    const domain = config.domain(CONFIG_DOMAIN);
    const raw = domain.get("ruby", 0);
    if (typeof raw === "number") {
        if (raw === 1) return true;
        if (raw === 0) return false;
    } else if (typeof raw === "boolean") {
        return raw;
    }
    warnOnce("cfg:ruby", `adv-jp-hover: config adv.ruby 需要 0 或 1（收到 ${String(raw)}）⇒ 用缺省 0（只画主词）`);
    return false;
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

/**
 * 字体度量：本字号下的全角 / 半角 advance 与行高。
 *
 * ★ **每帧至多 2 次 `draw.measure`**（而且只在字号变化时）：`国` 取全角宽 + 行高，`A` 取半角宽。
 *   ⛔ 不逐字 measure —— 首帧一页 60+ 个不重复字符就是 60+ 次宿主字体调用，会打爆 20 ms
 *   render 预算；宿主随后会**永久关掉**叠层（症状 = 只有第一页能用 / 切页后再也不出现）。
 */
interface FontAdvances {
    readonly size: number;
    readonly full: number;
    readonly half: number;
    readonly lineHeight: number;
}

let advances: FontAdvances | undefined;

/**
 * 取 / 缓存本字号的两个 advance 与行高（宿主 `measure` 的宽度 = 逐字 advance 之和）。
 *
 * @param draw RenderCtx 的绘制面。
 * @param size 像素字号。
 */
function fontAdvances(draw: RenderCtx["draw"], size: number): FontAdvances {
    if (advances !== undefined && advances.size === size) return advances;
    const full = draw.measure("国", { size });
    const half = draw.measure("A", { size });
    const fullWidth = Number.isFinite(full.width) && full.width > 0 ? full.width : size;
    const halfWidth = Number.isFinite(half.width) && half.width > 0 ? half.width : size / 2;
    const lineHeight = Number.isFinite(full.height) && full.height > 0 ? full.height : size;
    advances = { size, full: fullWidth, half: halfWidth, lineHeight };
    return advances;
}

/** 东亚**全角**码位区间（十进制；注释里写码位）。⛔ 半角片假名（U+FF61–U+FFDC）不在表内。 */
const FULL_WIDTH_RANGES: readonly (readonly [number, number])[] = [
    [11904, 40959], // U+2E80–U+9FFF：部首 / 假名 / 注音 / CJK 基本区
    [40960, 42127], // U+A000–U+A48F：彝文音节
    [44032, 55203], // U+AC00–U+D7A3：谚文音节
    [63744, 64255], // U+F900–U+FAFF：CJK 兼容
    [65040, 65055], // U+FE30–U+FE4F：CJK 兼容形式
    [65280, 65376], // U+FF00–U+FF60：全角形式
    [65504, 65510], // U+FFE0–U+FFE6：全角符号
    [131072, 262143], // U+20000–U+3FFFF：CJK 扩展 B 起
];

/**
 * 一个码位是不是全角（决定用哪个 advance）。
 *
 * @param ch 一个 Unicode 码位（`for-of` 给的是码位）。
 */
function isFullWidth(ch: string): boolean {
    const cp = ch.codePointAt(0);
    if (cp === undefined) return false;
    for (const range of FULL_WIDTH_RANGES) {
        if (cp >= range[0] && cp <= range[1]) return true;
    }
    return false;
}

/**
 * 整页日文按矩形可用宽度**按字符类折行**（全角 / 半角 advance 见 `fontAdvances`）。
 *
 * @param text 整页日文（`displayText(group.tokens, …)`）。
 * @param maxWidth 可用宽度（矩形宽 - 2×PAD）。
 * @param metric 本字号的度量（全角 / 半角 advance）。
 */
function wrapText(text: string, maxWidth: number, metric: FontAdvances): string[] {
    const lines: string[] = [];
    let line = "";
    let width = 0;
    for (const ch of text) {
        const advance = isFullWidth(ch) ? metric.full : metric.half;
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
 * 滤掉引擎私有区 / 控制码位（Sarasa 没有这些字形；见上面的常量注释）。
 *
 * @param text 一段原文。
 */
function visibleChars(text: string): string {
    let out = "";
    for (const ch of text) {
        const cp = ch.codePointAt(0);
        if (cp === undefined) continue;
        if (cp >= PUA_START && cp <= PUA_END) continue;
        if (cp <= C0_END) continue;
        if (cp >= DEL && cp <= C1_END) continue;
        out += ch;
    }
    return out;
}

/**
 * 拼出**可显示**的整页日文：**按基线页内行序**追加 `tokens` —— `text` 直接追加、`ruby` 追加主词
 * （`withRuby` 时再追加同字号 `（よみ）`）。⛔ 不用 `group.japanese.join("")`：那会丢振り仮名主词。
 *
 * @param tokens `group.tokens`。
 * @param withRuby 是否追加 `（よみ）`。
 */
function displayText(tokens: readonly PatchToken[], withRuby: boolean): string {
    let out = "";
    for (const token of tokens) {
        if (token.kind === "text") {
            out += visibleChars(token.text);
        } else {
            out += visibleChars(token.word);
            if (withRuby) out += "（" + visibleChars(token.reading) + "）";
        }
    }
    return out;
}

/**
 * 一页的折行缓存（键 = script + groupId + ruby + 矩形可用宽 + 字号）。
 * ★ 同一页每帧只 `draw.rect` + N 次 `draw.text`；换页 / 改矩形 / 改 ruby 才重折。
 */
interface WrappedPage {
    readonly script: string;
    readonly groupId: number;
    readonly ruby: boolean;
    readonly maxWidth: number;
    readonly size: number;
    readonly text: string;
    readonly lines: readonly string[];
}

let wrapped: WrappedPage | undefined;

/**
 * 取 / 缓存本页的折行结果（`group.tokens` 按 `withRuby` 拼成整页日文）。
 *
 * @param draw RenderCtx 的绘制面。
 * @param script 当前脚本名。
 * @param id 当前 group id。
 * @param tokens 当前页 `group.tokens`。
 * @param withRuby 是否追加 `（よみ）`。
 * @param maxWidth 可用宽度。
 * @param size 像素字号。
 */
function wrappedPage(
    draw: RenderCtx["draw"],
    script: string,
    id: number,
    tokens: readonly PatchToken[],
    withRuby: boolean,
    maxWidth: number,
    size: number,
): WrappedPage {
    if (
        wrapped !== undefined &&
        wrapped.script === script &&
        wrapped.groupId === id &&
        wrapped.ruby === withRuby &&
        wrapped.maxWidth === maxWidth &&
        wrapped.size === size
    ) {
        return wrapped;
    }
    const metric = fontAdvances(draw, size);
    const text = displayText(tokens, withRuby);
    wrapped = {
        script,
        groupId: id,
        ruby: withRuby,
        maxWidth,
        size,
        text,
        lines: wrapText(text, maxWidth, metric),
    };
    return wrapped;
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
    rubyOverride = parseRubyParam(ctx.params["advRuby"]);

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
                    // ★ 换页 / 换脚本 ⇒ 折行缓存作废（键里也有 script+groupId，这里是显式清掉旧页）。
                    wrapped = undefined;
                    const first = group.tokens.length === 0 ? "(无片段)" : displayText(group.tokens, false).slice(0, 24);
                    if (loggedFirstDraw) {
                        log.debug(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} tokens=${group.tokens.length} first=${first}`);
                    } else {
                        log.info(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} tokens=${group.tokens.length} first=${first}`);
                    }
                }
            }
            next();
        });
    }

    log.info(
        `adv-jp-hover: subscribed opcodes=${ADV_TEXT_OPCODES.length} hover=${forceHover ? "force(advHover=1)" : "mouse"} rect=${rectOverride === undefined ? "config/default" : "param"} ruby=${rubyOverride === undefined ? "config/default" : `param(${rubyOverride ? 1 : 0})`}`,
    );
}

/**
 * `render(rctx)`：hover 命中 / 诊断口强制 ⇒ 画不透明底 + 日文行。
 *
 * @param rctx RenderCtx（只有 draw / ui / config / game）。
 */
function render(rctx: RenderCtx): void {
    if (group === undefined || group.tokens.length === 0) return;
    // 脚本已经换走（例如回到 FIELD / TITLE）⇒ 不拿上一页的日文画在新场景上。
    // `game.script` 没有读数时是 `undefined`（⛔ 不编 0），那一档保持旧行为（照画）。
    const currentScript = rctx.game.script;
    if (currentScript !== undefined && currentScript !== groupScript) return;

    const rect = resolveRect(rctx.config);
    if (!forceHover) {
        const mouse = rctx.game.mouse();
        if (mouse === undefined || !inside(rect, mouse.x, mouse.y)) return;
    }

    const withRuby = resolveRuby(rctx.config);
    const maxWidth = rect.w - PAD * 2;
    const page = wrappedPage(rctx.draw, groupScript, groupId, group.tokens, withRuby, maxWidth, FONT_SIZE);
    if (page.text.length === 0) return;

    // ★ 每帧只有 `rect` + N 次 `text`（折行 / 拼串都走缓存）；鼠标不在矩形 ⇒ 上面已 return，
    //   这一帧**什么都不画** ⇒ 宿主的空 display list 会清掉上一帧叠层（hover 移出即还原）。
    const metric = fontAdvances(rctx.draw, FONT_SIZE);
    rctx.draw.rect(rect.x, rect.y, rect.w, rect.h, { fill: BACKGROUND_FILL });

    let y = rect.y + PAD;
    let drawn = 0;
    for (const line of page.lines) {
        if (y + metric.lineHeight + LINE_GAP > rect.y + rect.h) break;
        rctx.draw.text(rect.x + PAD, y, line, { size: FONT_SIZE, fill: TEXT_FILL });
        y += metric.lineHeight + LINE_GAP;
        drawn += 1;
    }

    if (!loggedFirstDraw) {
        loggedFirstDraw = true;
        log.info(
            `adv-jp-hover: first overlay frame=${rctx.game.frame} script=${groupScript} tokens=${group.tokens.length} ruby=${withRuby ? 1 : 0} lines=${drawn}/${page.lines.length} text=${page.text.slice(0, 200)}`,
        );
    }
}

const plugin = { name: "adv-jp-hover", start, render } satisfies PluginModule;

registerPlugin(plugin);
