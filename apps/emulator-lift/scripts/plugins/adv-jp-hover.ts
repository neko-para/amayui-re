// scripts/plugins/adv-jp-hover.ts —— 用户面插件：hover ADV 区域时用**半透明叠层**显示该页的**日文原文**
//
// 是什么
//   · 中文资源（已汉化 BIN）+ Amayui CN 照常显示；玩家把鼠标移到 ADV 文本区时，上面盖一块
//     半透明黑底（缺省 `#000000CC` = 80% 黑），用**标准字体**画该页的日文原文（含振假名）。
//   · 文本身份 = **指令 site**（`show-text` / `display-furigana` / `end-text-line`），
//     ⛔ 不做文本反查（见 `.tmp/plugin-adv-overlay/research.md` §C.0）。
//   · 日文来自宿主预加载的 ADV 索引（`--overlay-index <dir>`；索引**不在插件里**）。
//
// 订阅（任意脚本：`{opcode}` 形态，⛔ 不写死脚本名）
//   · `show-text` = 110、`display-furigana` = 406、`end-text-line` = 111（十进制写死是因为
//     `tools/test/script-map.test.mjs` 禁止插件里出现裸十六进制字面量）。
//   · 回调里 `ctx.patch.lookup(tick.now.script, tick.now.pos)`：命中且 `(script,groupId)` 变了才
//     `ctx.patch.group(...)` 取一页；取到的 group 存模块级变量给 `render` 用。
//   · 同时刷新「当前 ADV 层」：读 `ctx.patch.layout()` 给的 `layerRule`（来自 `CALLBACK_LOAD.BIN`
//     的 `i080` 两支），用 `ctx.read.global.get("int", rule.globalInt)` 选层。实测：
//     SN0000（旁白）`global-int 0 = 6` ⇒ 层 8；普通对话 `= 1` ⇒ 层 1。
//   · `ctx.patch.available === false`（没给 `--overlay-index` / 索引坏）⇒ `log.warn` **一次**并
//     **不装订阅**：插件静默不显示，不崩。
//
// 画法（`render(rctx)` 是唯一绘制口）
//   · **窗口矩形从脚本配置推导**（⛔ 不按脚本名硬编码）：
//       索引 manifest 的 `advLayout.layers[]` = `SYSTEM4.BIN` 的 `0x70`（层矩形）/ `0x79`（文本原点）/
//       `0x303`（对齐模式 + 基准）。运行期先按 `layerRule` 选层，再：
//         · 对齐模式 0（层 1，普通对话的下方窗口）：`x = 层左 + 原点 x`、`y = 层上 + 原点 y`，
//           宽 / 高 = 层矩形剩余部分；
//         · 对齐模式 1（层 8，SN0000 的居中旁白）：文本块按基准水平居中、在层内**垂直居中**。
//       `adv.rect`（配置域 `adv` 的对象）只作**显式覆盖 / 索引缺该字段时的兜底**；它不是主路径。
//   · `rctx.game.mouse()` 在 1280×720 参考系里命中矩形才画；没有鼠标读数 ⇒ 不画（⛔ 不编 0）。
//   · 颜色：底 `adv.bg`（缺省 `#000000CC`，alpha 由 renderer 合成）、正文 `adv.fg`（缺省
//     `#F0F0F0`）、振假名 `adv.rubyFg`（缺省 = `fg`）。`#RRGGBB` / `#RRGGBBAA` 都收；
//     非法值 ⇒ `log.warn` + 用缺省（⛔ 不静默）。
//   · `group.tokens` 是**按基线页内行序**的片段（索引 schema v2）：`text` 直接追加、`ruby` =
//     主词 + よみ。**振假名画在主词正上方**（小字号 `adv.rubySize`，缺省 12）：reading 以主词的
//     屏幕宽度居中；含 ruby 的行行高加 reading 高度；折行以 word 为不可分单元。
//   · PUA / C0/C1 仍逐字过滤（索引里有 U+E000…U+E003 这类排版控制符，Sarasa 无字形会变豆腐块）。
//   · 排版 / 折行按 `(script, groupId, 矩形宽, size, rubySize, 颜色)` **缓存**：同一页每帧只
//     `draw.rect` + N 次 `draw.text`；换页 / 改矩形 / 改颜色才重排。⛔ 不逐字 measure。
//   · **SCRIPT 限定**：`render` 只在 `rctx.game.script === groupScript` 时画；读数缺失
//     （`undefined` / 空串）或已切到别的脚本（加载界面 / FIELD / TITLE）⇒ 立即不画。
//
// ★ `adv.hover = 1`（诊断 / 截图口）：跳过鼠标命中检查、每帧都画。只为 CTest / 真 exe 截图取证；
//   ⛔ 不是玩家开关，正常用法是真实鼠标 hover（一帧延迟可接受）。
//
// 用法（cwd = apps/emulator-lift；用户面发行插件）
//   ./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
//     --game-dir ../../links/install --appdata <本树 .tmp 下的私有 appdata> \
//     --present window --plugin adv-jp-hover \
//     --overlay-index ../../dist/adv-overlay \
//     --std-font E:\Projects\amayui-re\corpus\assets\fonts\SarasaGothicSC\SarasaGothicSC-Regular.ttf
//   ★ dev 构建通常**不用给** `--std-font`：`LIFT_STD_FONT_PATH` 已指向同一份 Sarasa。
//   ★ 玩家自己读档进 ADV（本插件不读档、不点鼠标、不写盘、不 finish；Run 靠 `ctx.at` 常驻）。
//   ★ 设置（`<--appdata>/plugin-config.json`）：
//     `{"version":1,"domains":{"adv":{"bg":"#000000CC","fg":"#F0F0F0","rubyFg":"#F0F0F0",
//       "rubySize":12,"hover":0}}}`；`rect` 可作显式覆盖：
//     `{"adv":{"rect":{"x":250,"y":280,"w":800,"h":200}}}`（索引缺 `advLayout` 时也可用它兜底）。
//
// 未做（父级已知并接受）：逐行精确矩形（P3 宿主面；当前是"按层 + 文本块"的整块窗口）、
//   backlog / 读档重放兜底（`0x20a` / `0x1ce` 未证）、人名/说话人（不在三条指令里）、
//   系统日文字体 fallback。
//
// ★ 类型面：顶层 `registerPlugin({ name, start, render })`；只用 E1 可擦语法
//   （interface / type / 注解 / satisfies；⛔ enum / namespace / 构造参数属性）。

import type {
    ConfigDomain,
    PatchAdvLayer,
    PatchAdvLayout,
    PatchGroup,
    PatchToken,
    PluginModule,
    RenderCtx,
    RunCtx,
} from "@amayui/lift-plugin";

/** `show-text`（spec 62 的 ADV 主正文；一个视觉行一条）。 */
const SHOW_TEXT_OPCODE = 110;
/** `display-furigana`（同一页的振り仮名；site 仍要触发取页）。 */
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

/** 叠层内边距 / 字号 / 行距（px；1280×720 参考系）。 */
const PAD = 16;
const FONT_SIZE = 24;
/** 行高（px）：字号 + 行间；ruby 行另加 reading 高度。 */
const LINE_HEIGHT = FONT_SIZE + 8;
/** 振假名与主词之间的间隙（px）。 */
const RUBY_GAP = 2;

/** 缺省半透明底（80% 黑）与字色。 */
const DEFAULT_BG = "#000000CC";
const DEFAULT_FG = "#F0F0F0";
const DEFAULT_RUBY_SIZE = 12;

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
/** 索引的可选 `advLayout`（层几何 + 默认层规则；缺 ⇒ 退回 `adv.rect`）。 */
let advLayout: PatchAdvLayout | undefined;
/** 本拍选中的 ADV 文本层（由 `layerRule` + `ctx.read.global` 决定）。 */
let currentLayer: PatchAdvLayer | undefined;

/** `adv.hover = 1` 诊断口（跳过鼠标检查；`start` 从 `ctx.config` 读一次）。 */
let forceHover = false;

/** 已经 warn 过的键（⛔ 不刷屏；同一句只说一次）。 */
const warned: Record<string, boolean> = {};
/** 首帧叠层只打一行读数（证明真的画过；⛔ 不每帧刷）。 */
let loggedFirstDraw = false;
/** 首帧"因脚本不匹配而隐藏"只打一行读数（证明 SCRIPT 限定真的生效；⛔ 不每帧刷）。 */
let loggedScriptHide = false;

/** 一帧的颜色（配置 `adv.bg` / `adv.fg` / `adv.rubyFg`）。 */
interface Colors {
    readonly bg: string;
    readonly fg: string;
    readonly ruby: string;
}

/** 一个文字原子（要么是一个可折行字符，要么是一个不可分的 ruby 主词）。 */
type Atom =
    | { readonly kind: "char"; readonly text: string; readonly width: number }
    | {
          readonly kind: "ruby";
          readonly word: string;
          readonly reading: string;
          readonly width: number;
          readonly readingWidth: number;
      };

/** 一个视觉行（atoms 顺序 = 绘制顺序）。 */
interface RichLine {
    readonly atoms: readonly Atom[];
    readonly width: number;
    readonly hasRuby: boolean;
    readonly height: number;
}

/** 一页的排版结果（缓存键见 `layoutCacheKey`）。 */
interface PageLayout {
    readonly key: string;
    readonly lines: readonly RichLine[];
    readonly blockW: number;
    readonly blockH: number;
}

let pageLayout: PageLayout | undefined;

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
 * 读配置域（没有 appdata / 桥 ⇒ `null`，不是错误）。
 *
 * @param config `start` / `render` 的配置面。
 */
function configDomain(config: RunCtx["config"] | RenderCtx["config"]): ConfigDomain | null {
    if (config.available !== true) return null;
    return config.domain(CONFIG_DOMAIN);
}

/** `#RRGGBB` / `#RRGGBBAA`（大小写都收；沙箱里没有 RegExp，逐字符判）。 */
function isHexColor(value: unknown): value is string {
    if (typeof value !== "string") return false;
    if (value.length !== 7 && value.length !== 9) return false;
    if (value.charAt(0) !== "#") return false;
    for (let i = 1; i < value.length; i += 1) {
        const c = value.charAt(i);
        const digit = c >= "0" && c <= "9";
        const lower = c >= "a" && c <= "f";
        const upper = c >= "A" && c <= "F";
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

/**
 * 读一个颜色；缺失 ⇒ `fallback`，非法 ⇒ warn + `fallback`（⛔ 不静默）。
 *
 * @param domain 配置域（不可用 = null）。
 * @param key `bg` / `fg` / `rubyFg`。
 * @param fallback 缺省颜色。
 */
function readColor(domain: ConfigDomain | null, key: string, fallback: string): string {
    if (domain === null) return fallback;
    const raw = domain.get(key, fallback);
    if (isHexColor(raw)) return raw;
    warnOnce("cfg:" + key, `adv-jp-hover: config adv.${key} 需要 #RRGGBB 或 #RRGGBBAA（收到 ${String(raw)}）⇒ 用缺省 ${fallback}`);
    return fallback;
}

/**
 * 读 `adv.rubySize`（缺省 12；必须是 4..64 的有限整数）。
 *
 * @param domain 配置域（不可用 = null）。
 */
function readRubySize(domain: ConfigDomain | null): number {
    if (domain === null) return DEFAULT_RUBY_SIZE;
    const raw = domain.get("rubySize", DEFAULT_RUBY_SIZE);
    if (typeof raw === "number" && Number.isFinite(raw) && Number.isInteger(raw) && raw >= 4 && raw <= 64) {
        return raw;
    }
    warnOnce(
        "cfg:rubySize",
        `adv-jp-hover: config adv.rubySize 需要 4..64 的整数（收到 ${String(raw)}）⇒ 用缺省 ${DEFAULT_RUBY_SIZE}`,
    );
    return DEFAULT_RUBY_SIZE;
}

/**
 * 读一个矩形字段：有限数字才收，否则 `null`。
 *
 * @param value 待校验值。
 */
function finiteNumber(value: unknown): number | null {
    return typeof value === "number" && Number.isFinite(value) ? value : null;
}

/**
 * 读 `adv.rect` 显式覆盖（对象；四个字段齐全且 w/h > 0 才收）。
 *
 * @param domain 配置域（不可用 = null）。
 */
function readRectOverride(domain: ConfigDomain | null): Rect | undefined {
    if (domain === null) return undefined;
    const raw = domain.get("rect", undefined);
    if (raw === undefined || raw === null) return undefined;
    if (typeof raw !== "object") {
        warnOnce("cfg:rect", `adv-jp-hover: config adv.rect 需要对象 {x,y,w,h}（收到 ${String(raw)}）⇒ 忽略`);
        return undefined;
    }
    const obj = raw as Record<string, unknown>;
    const x = finiteNumber(obj.x);
    const y = finiteNumber(obj.y);
    const w = finiteNumber(obj.w);
    const h = finiteNumber(obj.h);
    if (x === null || y === null || w === null || h === null || w <= 0 || h <= 0) {
        warnOnce("cfg:rect", "adv-jp-hover: config adv.rect 需要 {x,y,w,h}（w/h > 0）⇒ 忽略");
        return undefined;
    }
    return { x, y, w, h };
}

/**
 * 本帧是否**强制画**（跳过鼠标命中检查）：配置域 `adv.hover` = `1` / `true`（缺省 `0` = 按鼠标）。
 *
 * @param config `start` / `render` 的配置面。
 */
function resolveHover(config: RunCtx["config"]): boolean {
    const domain = configDomain(config);
    if (domain === null) return false;
    const raw = domain.get("hover", 0);
    if (typeof raw === "number") {
        if (raw === 1) return true;
        if (raw === 0) return false;
    } else if (typeof raw === "boolean") {
        return raw;
    } else if (typeof raw === "string") {
        const text = raw.trim().toLowerCase();
        if (text === "1" || text === "true") return true;
        if (text === "0" || text === "false") return false;
    }
    warnOnce("cfg:hover", `adv-jp-hover: config adv.hover 需要 0 或 1（收到 ${String(raw)}）⇒ 用缺省 0（鼠标命中才画）`);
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
 * 一个字在当前字号下的 advance（全角 = size、半角 = size/2；宿主 `measure` 的宽度 = 逐字 advance 之和）。
 *
 * @param ch 一个 Unicode 码位。
 * @param size 像素字号。
 */
function charWidth(ch: string, size: number): number {
    return isFullWidth(ch) ? size : size / 2;
}

/**
 * 一段字符串的宽度（逐字 advance 求和；⛔ 不 measure）。
 *
 * @param text 一段文本。
 * @param size 像素字号。
 */
function textWidth(text: string, size: number): number {
    let width = 0;
    for (const ch of text) width += charWidth(ch, size);
    return width;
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
 * 缓存键：脚本 / group / 可用宽 / 字号 / ruby 字号 / 三个颜色 / 折行字宽（FONT_SIZE 固定）。
 *
 * @param script 当前脚本名。
 * @param id 当前 group id。
 * @param maxWidth 可用宽度。
 * @param rubySize 振假名字号。
 * @param colors 本帧颜色。
 */
function layoutCacheKey(script: string, id: number, maxWidth: number, rubySize: number, colors: Colors): string {
    return `${script}\u0000${id}\u0000${maxWidth}\u0000${FONT_SIZE}\u0000${rubySize}\u0000${colors.bg}\u0000${colors.fg}\u0000${colors.ruby}`;
}

/**
 * 把一页 `tokens` 排成视觉行：字符可折行、ruby 主词是不可分单元；ruby 行行高加 reading。
 *
 * @param tokens `group.tokens`。
 * @param maxWidth 可用宽度（矩形宽 - 2×PAD）。
 * @param rubySize 振假名字号。
 * @param key 缓存键。
 */
function buildLayout(tokens: readonly PatchToken[], maxWidth: number, rubySize: number, key: string): PageLayout {
    const lines: RichLine[] = [];
    let atoms: Atom[] = [];
    let width = 0;
    let hasRuby = false;

    const flush = (): void => {
        if (atoms.length === 0) return;
        lines.push({
            atoms,
            width,
            hasRuby,
            height: LINE_HEIGHT + (hasRuby ? rubySize + RUBY_GAP : 0),
        });
        atoms = [];
        width = 0;
        hasRuby = false;
    };

    for (const token of tokens) {
        if (token.kind === "text") {
            for (const ch of visibleChars(token.text)) {
                const w = charWidth(ch, FONT_SIZE);
                if (width > 0 && width + w > maxWidth) flush();
                atoms.push({ kind: "char", text: ch, width: w });
                width += w;
            }
            continue;
        }
        const word = visibleChars(token.word);
        const reading = visibleChars(token.reading);
        if (word.length === 0) continue;
        const wordWidth = textWidth(word, FONT_SIZE);
        if (width > 0 && width + wordWidth > maxWidth) flush();
        atoms.push({
            kind: "ruby",
            word,
            reading,
            width: wordWidth,
            readingWidth: textWidth(reading, rubySize),
        });
        width += wordWidth;
        hasRuby = true;
    }
    flush();

    let blockW = 0;
    let blockH = 0;
    for (const line of lines) {
        blockW = Math.max(blockW, line.width);
        blockH += line.height;
    }
    return { key, lines, blockW, blockH };
}

/**
 * 取 / 缓存本页排版（同一页每帧不重排）。
 *
 * @param script 当前脚本名。
 * @param id 当前 group id。
 * @param tokens `group.tokens`。
 * @param maxWidth 可用宽度。
 * @param rubySize 振假名字号。
 * @param colors 本帧颜色。
 */
function pageLayoutFor(
    script: string,
    id: number,
    tokens: readonly PatchToken[],
    maxWidth: number,
    rubySize: number,
    colors: Colors,
): PageLayout {
    const key = layoutCacheKey(script, id, maxWidth, rubySize, colors);
    if (pageLayout !== undefined && pageLayout.key === key) return pageLayout;
    pageLayout = buildLayout(tokens, maxWidth, rubySize, key);
    return pageLayout;
}

/**
 * 本帧矩形：`adv.rect` 显式覆盖 > 由 `advLayout` 的层几何推导。
 *
 * 推导规则（见文件头）：
 *   · 对齐模式 1（居中）：文本块按「层左 + 原点 x + 基准」水平居中、在层内垂直居中；
 *   · 其它（模式 0 / 未知）：文本从「层左 + 原点 x / 层上 + 原点 y」开始，宽高取层剩余部分。
 *
 * @param override `adv.rect`（显式覆盖；有就不推导）。
 * @param layer 当前层（没有 ⇒ `undefined`）。
 * @param layout 本页排版（算文本块宽高）。
 */
function resolveRect(override: Rect | undefined, layer: PatchAdvLayer | undefined, layout: PageLayout): Rect | null {
    if (override !== undefined) return override;
    if (layer === undefined) return null;
    const originX = Math.max(0, layer.originX);
    const originY = Math.max(0, layer.originY);
    if (layer.alignMode === 1) {
        const w = Math.max(1, layout.blockW + PAD * 2);
        const h = Math.max(1, layout.blockH + PAD * 2);
        const centerX = layer.x + originX + layer.alignBase;
        const x = Math.round(centerX - w / 2);
        const y = Math.round(layer.y + (layer.h - h) / 2);
        return { x, y, w, h };
    }
    const x = layer.x + originX - PAD;
    const y = layer.y + originY - PAD;
    const w = Math.max(1, layer.x + layer.w - x);
    const h = Math.max(1, layer.y + layer.h - y);
    return { x, y, w, h };
}

/**
 * 用 `ctx.read.global` 刷新当前 ADV 层（Run 侧；每拍一次，便宜）。
 *
 * @param ctx RunCtx（`ctx.read` 只在这里）。
 * @param tick 当前回调的脚本（只用于日志去重，不参与选层）。
 */
function refreshLayer(ctx: RunCtx, script: string): void {
    const layout = advLayout;
    const rule = layout?.rule;
    if (layout === undefined || rule === undefined) {
        currentLayer = undefined;
        return;
    }
    let value = 0;
    try {
        value = ctx.read.global.get("int", rule.globalInt);
    } catch {
        // 读口缺席（旧宿主）⇒ 不选层；插件退回 `adv.rect`（若配置了）。
        return;
    }
    const layerId = value === rule.equals ? rule.whenTrue : rule.whenFalse;
    const layer = layout.layers.find((item) => item.layer === layerId);
    if (layer !== currentLayer) {
        currentLayer = layer;
        // 换层 ⇒ 排版缓存靠 key 失效（maxWidth 变了）；这里只打一行读数。
        if (layer !== undefined) {
            log.debug(
                `adv-jp-hover: layer=${layer.layer} (global-int ${rule.globalInt}=${value}) rect=${layer.x},${layer.y},${layer.w},${layer.h} origin=${layer.originX},${layer.originY} align=${layer.alignMode}/${layer.alignBase} script=${script}`,
            );
        }
    }
}

/**
 * `start(ctx)`：读配置 + 索引几何，装三条 `ctx.at` 订阅（Run 侧）。
 *
 * @param ctx RunCtx（`ctx.patch` / `ctx.read` 只在这里有）。
 */
function start(ctx: RunCtx): void {
    // ★ 诊断口在 patch 检查**之前**读：没有索引时也照实反映配置（但不装订阅、不画）。
    forceHover = resolveHover(ctx.config);
    const patch = ctx.patch;
    if (patch === undefined || patch === null || patch.available !== true) {
        const reason = patch !== undefined && patch !== null && typeof patch.reason === "string" ? `（${patch.reason}）` : "";
        warnOnce(
            "patch:unavailable",
            `adv-jp-hover: ctx.patch 不可用${reason}；需要 --overlay-index <dist/adv-overlay> ⇒ 不装订阅、不显示日文（不崩）`,
        );
        return;
    }
    advLayout = typeof patch.layout === "function" ? patch.layout() : undefined;
    if (advLayout === undefined) {
        warnOnce(
            "layout:unavailable",
            "adv-jp-hover: 索引没有 advLayout（旧索引？）⇒ 无法从脚本配置推导窗口；只画 adv.rect 显式覆盖（没配就不画）",
        );
    }

    for (const opcode of ADV_TEXT_OPCODES) {
        ctx.at({ opcode }, (tick, next) => {
            const script = tick.now.script;
            refreshLayer(ctx, script);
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
                    // ★ 换页 / 换脚本 ⇒ 排版缓存作废（键里也有 script+groupId，这里是显式清掉旧页）。
                    pageLayout = undefined;
                    const firstToken = group.tokens[0];
                    const first = firstToken === undefined
                        ? "(无片段)"
                        : visibleChars(firstToken.kind === "text" ? firstToken.text : firstToken.word).slice(0, 24);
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

    const rule = advLayout?.rule;
    log.info(
        `adv-jp-hover: subscribed opcodes=${ADV_TEXT_OPCODES.length} hover=${forceHover ? "force(adv.hover=1)" : "mouse"} ` +
            `layerRule=${rule === undefined ? "none" : `global-int ${rule.globalInt} == ${rule.equals} ⇒ ${rule.whenTrue} else ${rule.whenFalse}`}`,
    );
}

/**
 * `render(rctx)`：脚本匹配 + hover 命中 / 诊断口强制 ⇒ 画半透明底 + 日文行（ruby 在主词上方）。
 *
 * @param rctx RenderCtx（只有 draw / ui / config / game）。
 */
function render(rctx: RenderCtx): void {
    if (group === undefined || group.tokens.length === 0) return;
    // ★ **SCRIPT 限定**：读数缺失（undefined / 空串）或已切到别的脚本 ⇒ 立即不画。
    //   加载界面 / FIELD / TITLE 都有自己的脚本名 ⇒ 上一页的日文不会画上去。
    const currentScript = rctx.game.script;
    if (currentScript === undefined || currentScript === "" || currentScript !== groupScript) {
        if (!loggedScriptHide) {
            loggedScriptHide = true;
            log.info(
                `adv-jp-hover: hide overlay (game.script=${currentScript === undefined ? "undefined" : String(currentScript)} != group=${groupScript})`,
            );
        }
        return;
    }

    const domain = configDomain(rctx.config);
    const colors: Colors = {
        bg: readColor(domain, "bg", DEFAULT_BG),
        fg: readColor(domain, "fg", DEFAULT_FG),
        ruby: readColor(domain, "rubyFg", readColor(domain, "fg", DEFAULT_FG)),
    };
    const rubySize = readRubySize(domain);
    const override = readRectOverride(domain);

    // 可用宽度：显式覆盖优先；否则用层剩余宽度（对齐模式 1 的文本块宽度由排版自然决定）。
    const maxWidth = override !== undefined
        ? Math.max(1, override.w - PAD * 2)
        : currentLayer !== undefined
          ? Math.max(1, currentLayer.w - Math.max(0, currentLayer.originX) - PAD * 2)
          : 1;
    if (override === undefined && currentLayer === undefined) {
        warnOnce(
            "layout:no-layer",
            "adv-jp-hover: 没有可用的 ADV 层（索引缺 advLayout 或 ctx.read 缺席）⇒ 不画；用 adv.rect 显式覆盖",
        );
        return;
    }

    const layout = pageLayoutFor(groupScript, groupId, group.tokens, maxWidth, rubySize, colors);
    if (layout.lines.length === 0) return;
    const rect = resolveRect(override, currentLayer, layout);
    if (rect === null) return;

    if (!forceHover) {
        const mouse = rctx.game.mouse();
        if (mouse === undefined || !inside(rect, mouse.x, mouse.y)) return;
    }

    // ★ 每帧只有 `rect` + 每行几次 `text`（排版 / 拼串都走缓存）；鼠标不在矩形 ⇒ 上面已 return，
    //   这一帧**什么都不画** ⇒ 宿主的空 display list 会清掉上一帧叠层（hover 移出即还原）。
    rctx.draw.rect(rect.x, rect.y, rect.w, rect.h, { fill: colors.bg });

    let y = rect.y + PAD;
    let drawn = 0;
    for (const line of layout.lines) {
        if (y + line.height > rect.y + rect.h) break;
        const textY = y + (line.hasRuby ? rubySize + RUBY_GAP : 0);
        let x = rect.x + PAD;
        let run = "";
        let runX = x;
        const flushRun = (): void => {
            if (run.length === 0) return;
            rctx.draw.text(runX, textY, run, { size: FONT_SIZE, fill: colors.fg });
            run = "";
        };
        for (const atom of line.atoms) {
            if (atom.kind === "char") {
                if (run.length === 0) runX = x;
                run += atom.text;
                x += atom.width;
                continue;
            }
            flushRun();
            const readingX = x + (atom.width - atom.readingWidth) / 2;
            if (atom.reading.length > 0) {
                rctx.draw.text(readingX, y, atom.reading, { size: rubySize, fill: colors.ruby });
            }
            rctx.draw.text(x, textY, atom.word, { size: FONT_SIZE, fill: colors.fg });
            x += atom.width;
        }
        flushRun();
        y += line.height;
        drawn += 1;
    }

    if (!loggedFirstDraw) {
        loggedFirstDraw = true;
        log.info(
            `adv-jp-hover: first overlay frame=${rctx.game.frame} script=${groupScript} tokens=${group.tokens.length} ` +
                `ruby=${rubySize} lines=${drawn}/${layout.lines.length} rect=${rect.x},${rect.y},${rect.w},${rect.h} ` +
                `colors=${colors.bg}/${colors.fg}/${colors.ruby} text=${visibleChars(group.tokens.map((t) => (t.kind === "text" ? t.text : t.word)).join("")).slice(0, 160)}`,
        );
    }
}

const plugin = { name: "adv-jp-hover", start, render } satisfies PluginModule;

registerPlugin(plugin);
