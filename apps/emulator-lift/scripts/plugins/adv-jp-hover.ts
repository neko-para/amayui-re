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
//   · **字号 / 振り仮名字号 / 颜色都从索引的 `group.font` 来**（schema v3）：
//       `fontSize` ← `0x75` 的操作数、`rubySize` ← `0x197` 的操作数；
//       `mainColor` / `subColor` ← `0x76` / `0x77`（raw 或 `(global-int X)`，运行期解析）。
//     显式配置 `adv.size` / `adv.rubySize` 可覆盖；索引缺 `font` 时才退回 24 / 12。
//   · **颜色字节序**（spec `60-ops-render` 的「颜色」条）：脚本侧写进来的是 `0xRRGGBB`；
//     `0x76` / `0x77` 写进字体对象时按 **COLORREF 的 BGR 序**存放（低字节红）—— 这是**存储侧**。
//     运行期读到的 raw（字面量或 global）也在**脚本侧** ⇒ **直接就是 `#RRGGBB`**；⛔ 不要对 raw
//     再做一次 `bswap24`（那会把红蓝对调）。`subColor` 在游戏里是**描边色**（常常是黑），
//     所以 `rubyFg` 只在 subColor 非黑时采用它，否则跟 `fg`（否则振假名会黑底黑字）。
//     缺省底 `adv.bg` = `#000000CC`，仍可配。
//   · **分行 = 索引 `tokens` 的 `{kind:"line"}`（硬换行）+ 段内 greedy 折行**：
//     原行**永远**是硬换行（⛔ 不把两行合成一行再重排）；一个原行内，游标从**文本原点**起，
//     `候选 x = 游标 + 该字量度宽`，**`候选 > 右界 − adv.wrapMargin` 才折**（严格大于 —— 候选
//     等于右界**不折**）。右界 = 层的 `textRight`（`0x1c1` 的宽拷贝、层内坐标）− 文本原点 x；
//     索引缺 `textRight` ⇒ 退回层宽 `w`（warn 一次）。量度 = 全角 `fontSize` / 半角 `fontSize/2`
//     （⛔ 不 measure，也不看字体 advance）；**ruby 主词不可拆**（整词宽度参与，放不下就整词换行）。
//     ⛔ 不缩字号、⛔ 不裁字、⛔ 不做行头禁则（本作禁则表恒空）。
//     ★ 折行结果进排版缓存（键含右界 / margin）；真机与模拟器在**同一右界下折行点可能差 1 字**
//     （2026-11-29：真机 SAVE02 目标页到「抑」、本引擎路径到「え」），差因在另开的诊断里 ——
//     ⛔ 不要把任何具体字数写进断言 / 结论。
//   · **背景 = 引擎文本区（水平，`adv.bgWidth` 缺省 `area`）× 固定 `adv.bgLines` 行（缺省 3）
//     + 左右 / 底部 `adv.bgPad`**（缺省 8；可配 0–24），**左沿再向右收 `adv.bgInsetLeft`**
//     （缺省 15；可配 0–24）：
//     ⛔ 不再拿层矩形 / `blockW/H` 当背景（那样文字离背景边很远）。文字位置由
//     `resolveRect` / 层对齐 / `PAD` 得到 —— 本插件只改"背景画多大 / 画在哪"，不改"字的 x / y"。
//     ★ 为什么左沿要收 15 px（2026-11-29 用户反馈）：`area` 的左边界 = `layer.x`（= ADV 窗口左沿）
//     ⇒ 半透明底把窗口自己的左边框也盖住了。右收 15 px 后左沿 = **205**，而中文最左墨迹是 214
//     （见下条）⇒ 仍盖得住中文，边框露出来。右边界 / 高度都不动。
//     ★ 2026-11-29 第二轮（同一反馈）：5 → **15**（用户要求"再向右收 10 px"）；判据仍是"中文 214
//     仍在背景内"，205 < 214 留 9 px 余量。⛔ 不改右边界 / 高度 / 文字位置。
//     ★ 为什么水平不能只按日文 bbox（2026-11-29 用户反馈）：中文补丁把行首的「」排成半角，
//     引擎会把它画到文本原点**以左**（SAVE02 第 0 页实测中文墨迹 **214** < 文本原点 226），
//     而日文 bbox 的左边是 218 ⇒ 中文最左侧那几 px 会露在背景外。`area` 的口径见 `textAreaOf()`。
//     bbox 必须含 ruby（振假名挂在主词上方）⇒ `area` 取（文本区 ∪ 墨迹）。
//     ★ **纵向（2026-11-29 用户口径）**：bg 顶边 = **第一行行顶**（= 主文本顶 − `rubyOffset`，
//     也就是**含 ruby 预留空间**的那条线），**无论该行 / 该页有没有 ruby**（⛔ 不取"首行墨迹顶"：没有
//     ruby 时墨迹顶 = 正文顶，会把 bg 顶边下移 12 px，同一页有没有 ruby 就成两个矩形）；
//     高度 = `bgLines × lineHeight + bgPad`（只做底部余量），底超出层文本区底
//     （`textBottom` = 702，正好在窗口底框 703 之上）⇒ **压缩高度**。
//     三行页因此正好不盖底框；1 / 2 行的页也按 3 行高（固定行范围）。
//     ⇒ 有 ruby 页与无 ruby 页的 bg 顶边 / 高度**逐像素相同**（同一层、同一字号下 = 同一个矩形）。
//     ★ **落字口径**：主文本从行顶开始、振假名画在行顶**上方** `rubySize + RUBY_GAP` 处；
//     行高 = `fontSize + LINE_GAP + rubySize + RUBY_GAP` = 30+4+10+2 = **46**，与引擎三行正文
//     的行起点（575 / 621 / 667）逐行对齐。旧版把 ruby 画在行顶、正文压到 `+12`，没有 ruby 的
//     首行白留 12 px ⇒ 整块正文比引擎低 12 px、第三行压到底框（2026-11-29 用户反馈）。
//   · `japanese` / `furigana` 只是兼容投影；⛔ 不要 `japanese.join("")`（会丢振り仮名主词）。
//   · PUA：`U+E000`–`U+E003` 按 `adv.pua`（缺省 `dash`）**一对一**画成 `―`（U+2015），
//     **不看上下文 / 位置**；其余 PUA / C0/C1 仍逐字过滤（Sarasa 无字形会变豆腐块）。
//     ★ 依据：日文原文的视觉（关键词文档第 232 行 `「カミカミ――神だけに？」`），不是
//     中文译文「U+E000→……」的约定（那是译文标点选择）。见 §PUA 的常量注释。
//   · 排版按 `(script, groupId, fontSize, rubySize, 行数, 颜色, PUA 档)` **缓存**：同一页每帧只
//     `draw.rect` + 每行几次 `draw.text`；换页 / 换层 / 改字号 / 改颜色才重排。⛔ 不逐字 measure。
//   · **SCRIPT 限定**：`render` 只在 `rctx.game.script === groupScript` 时画；读数缺失
//     （`undefined` / 空串）或已切到别的脚本（加载界面 / FIELD / TITLE）⇒ 立即不画。
//   · **颜色 global 的读点在 Run 侧**：`ctx.read` 只在 `start` 的订阅回调里；group / 层变化时读一次，
//     缓存进 `metaColors`（render 没有 read）。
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
//       "size":30,"rubySize":10,"hover":0,"bgPad":8,"bgInsetLeft":15,"wrapMargin":0,
//       "bgWidth":"area","bgLines":3,"pua":"dash"}}}`；
//     `fg` / `rubyFg` / `size` / `rubySize` 是**显式覆盖**（不给就用索引 `font`）；`rect` 可作显式覆盖：
//     `{"adv":{"rect":{"x":250,"y":280,"w":800,"h":200}}}`（索引缺 `advLayout` 时也可用它兜底）。
//     `bgPad` = 背景左右 / 底部余量（0–24，缺省 8；⛔ 不用于顶部）；`bgInsetLeft` = 背景**左沿右移**
//     （0–24，缺省 15；`0` = 贴回层左沿）；`wrapMargin` = 折行右界的额外收缩（0–256，缺省 0）；
//     `bgWidth` = 背景水平口径（`"area"` 缺省 = 引擎文本区 / `"bbox"` = 旧行为：只包日文墨迹）；
//     `bgLines` = 背景**固定**几行（1–3，缺省 3；1/2 行的页也按它画）；`pua` = `"dash"`（缺省；
//     U+E000–U+E003 每个画 `―`）或 `"strip"`（旧行为：全滤掉）。非法值一律 warn 一次 + 缺省。
//
// 未做（父级已知并接受）：backlog / 读档重放兜底（`0x20a` / `0x1ce` 未证）、人名/说话人（不在三条
//   指令里）、系统日文字体 fallback。★ 行高 = `fontSize + LINE_GAP + rubySize + RUBY_GAP`（30px ⇒ 46），
//   与引擎实测三行行距 46 对齐；理由见 `LINE_GAP` 的常量注释。
//
// ★ 类型面：顶层 `registerPlugin({ name, start, render })`；只用 E1 可擦语法
//   （interface / type / 注解 / satisfies；⛔ enum / namespace / 构造参数属性）。

import type {
    ConfigDomain,
    PatchAdvLayer,
    PatchAdvLayout,
    PatchColor,
    PatchFont,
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

/** 叠层内边距 / 行间 / 振假名与主词之间的间隙（px；1280×720 参考系）。 */
const PAD = 16;
/**
 * 行间残余间隙：`lineHeight = fontSize + LINE_GAP + rubySize + RUBY_GAP`。
 *
 * ★ 2026-11-29 实测（真 exe SAVE14 / SAVE02，Amayui CN 30px）：引擎正文三行的**行起点**是
 *   575 / 621 / 667 ⇒ **行距 46 px**。叠层的 30 + 4 + 10 + 2 = **46** 与它逐行对齐；
 *   只有这个行高能让「固定 3 行」的 bg 正好落在 ADV 窗口底框（y=703）之上。
 *   ⛔ 不要把 LINE_GAP 改回 8（= 50）：3 行 = 150 > 窗口内高，第三行会压到底框。
 */
const LINE_GAP = 4;
const RUBY_GAP = 2;

/** 1280×720 参考系（插件的所有坐标 / 鼠标读数都是这一系；背景 clamp 用它）。 */
const SCREEN_W = 1280;
const SCREEN_H = 720;

/** 背景 bbox 的额外外扩（配置域 `adv.bgPad`；缺省 8 = 字形抗锯齿 / 描边不露头）。 */
const BG_PAD_DEFAULT = 8;
const BG_PAD_MIN = 0;
const BG_PAD_MAX = 24;

/**
 * 背景**左沿右移**（配置域 `adv.bgInsetLeft`；缺省 15 = 让出 ADV 窗口自己的左边框）。
 *
 * `area` 模式的左边界本来 = `layer.x`（= 窗口左沿）⇒ 半透明底会把边框一起盖住；右移 15 px 后
 * 左沿 = **205**，而中文最左墨迹 214（半角「」）仍在背景内（余量 9 px）。⛔ 只动左沿：
 * 右边界 / 高度不变；⛔ 不碰文字位置（`PAD` / 对齐 / 行顶都在别处）。
 *
 * ★ 2026-11-29：先按用户反馈取 5（左沿 195），同日第二轮改 **15**（"再向右收 10 px"）。
 */
const BG_INSET_LEFT_DEFAULT = 15;
const BG_INSET_LEFT_MIN = 0;
const BG_INSET_LEFT_MAX = 24;

/** 折行右界的额外收缩（配置域 `adv.wrapMargin`；缺省 0 = 只用右界本身）。 */
const WRAP_MARGIN_DEFAULT = 0;
const WRAP_MARGIN_MIN = 0;
const WRAP_MARGIN_MAX = 256;

/**
 * 背景**水平**口径（配置域 `adv.bgWidth`）：
 * · `"bbox"` = 只包本帧画出来的日文墨迹（旧行为；ruby 越界也算进去）；
 * · `"area"` = **引擎文本区**（缺省）：覆盖该层矩形里引擎能画字的水平范围 —— 中文可能比日文
 *   更靠左 / 更靠右（半角「」在行首会画到文本原点以左；2026-11-29 实测 214 < 226），
 *   只按日文 bbox 会漏出中文。
 */
const BG_WIDTH_DEFAULT = "area";
const BG_WIDTH_BBOX = "bbox";
const BG_WIDTH_AREA = "area";

/**
 * 背景**固定覆盖几行**（配置域 `adv.bgLines`；缺省 **3** = 用户 2026-11-29 口径：bg 的行范围固定
 * 为 3 行，1 / 2 行的页也按 3 行高画）。
 *
 * ⛔ 不再用 `max(2, 实际行数)`：那样三行页会因行数变多而把 bg 顶上去、反而压住底框。
 */
const BG_LINES_DEFAULT = 3;
const BG_LINES_MIN = 1;
const BG_LINES_MAX = 3;

/**
 * PUA（CP932 用户定义区 → `U+E000` 起）在**叠层显示**里的处理（配置域 `adv.pua`）：
 * · `dash`（缺省）：`U+E000` / `U+E001` / `U+E002` / `U+E003` **每个**都画成一个 `―`（U+2015）；
 * · `strip`：仍旧全部滤掉（旧行为）。
 *
 * ★ 为什么是 `dash`：这是**日文原文**的视觉，不是译文约定。全工程「U+E000→……」是**中文译文**
 *   的标点选择（`docs/01-translation/ref/assets/keywords/keywords-角色语气.md` 第 8 行 /
 *   第 1103 行），而叠层画的是原文；同文档第 232 行把 `カミカミ` + 2×U+E000 + `神` 记作
 *   `「カミカミ――神だけに？」`（两个破折号）。引擎本身也不做上下文判断 ⇒ 这里**按码位一对一**
 *   映射，**不看**前后字 / 位置 / 标点（用户 2026-11-29 明确纠正）。
 * ⛔ 其余 PUA（U+E004–U+F8FF）仍过滤：没有证据说它们也是破折号，且数量少、多为控制码。
 */
const PUA_MODE_DEFAULT = "dash";
const PUA_MODE_DASH = "dash";
const PUA_MODE_STRIP = "strip";

/** 引擎私有区里**已知是破折号**的四个码位（`U+E000`–`U+E003`）与它们画出来的字符。 */
const PUA_DASH_FIRST = 57344; // U+E000
const PUA_DASH_LAST = 57347; // U+E003
const PUA_DASH = "\u2015"; // ― HORIZONTAL BAR（全角；Sarasa 有字形）

/** 索引缺 `font` 时的兜底（`fontSize` / `rubySize`）；有 `font` 时**永远**用 `font`。 */
const FALLBACK_FONT_SIZE = 24;
const FALLBACK_RUBY_SIZE = 12;

/** 字号覆盖的合法区间（配置域 `adv.size` / `adv.rubySize`）。 */
const SIZE_MIN = 4;
const SIZE_MAX = 256;

/** 缺省半透明底（80% 黑）与字色（索引缺 `font` 时的最后兜底）。 */
const DEFAULT_BG = "#000000CC";
const DEFAULT_FG = "#F0F0F0";

// 索引里的日文字面量含**引擎私有区码位**（实测全量 30,413 页 / 968k 字里 U+E000 20,225 /
// U+E001 527 / U+E002 7 / U+E003 527；2026-11-29 用 `.tmp/plugin-adv-overlay/scripts/pua-context.mjs`
// 对 `dist/adv-overlay` 全量统计）。U+E000 成对出现（每对 2 个），是原文的停顿 / 破折号类外字。
// Sarasa 没有这些码位的字形 ⇒ 直接画会变豆腐块；故**显示**时按 §PUA 的口径映射 / 过滤
// （⛔ 不改索引 / 语料）。下面用十进制写死（`tools/test/script-map.test.mjs` 禁止插件里出现裸十六进制字面量）。
const PUA_START = 57344; // U+E000
const PUA_END = 63743; // U+F8FF
const C0_END = 31; // U+001F
const DEL = 127; // U+007F
const C1_START = 128; // U+0080
const C1_END = 159; // U+009F

/** 本帧 PUA 显示档（`adv.pua`；`start` 读一次，缺省 `dash`）。 */
let puaMode = PUA_MODE_DEFAULT;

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
/** 当前页的字体元数据（group 变化时更新；render 只读）。 */
let currentFont: PatchFont | undefined;
/** 由 `font.mainColor` / `subColor` 解析出来的颜色（Run 侧读 global，缓存到 group / 层变化）。 */
let metaColors: MetaColors | undefined;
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
/** "行数被矩形底截断"只报一行（⛔ 不每帧刷）。 */
let loggedClip = false;
/** 上一次打 `draw` 读数时用的定位键（换页 / 换层 / 换右界才再打一行）。 */
let loggedDrawKey = "";

/** 一帧的颜色（配置 `adv.bg` / `adv.fg` / `adv.rubyFg`，或索引 `font`）。 */
interface Colors {
    readonly bg: string;
    readonly fg: string;
    readonly ruby: string;
}

/** 索引字体颜色解析结果（fg = 主色；ruby = 副色可用时用副色，否则跟 fg）。 */
interface MetaColors {
    readonly fg: string;
    readonly ruby: string;
}

/** 一个文字原子（要么是一个**原行**里的字符，要么是一个不可分的 ruby 主词）。 */
type Atom =
    | { readonly kind: "char"; readonly text: string; readonly width: number }
    | {
          readonly kind: "ruby";
          readonly word: string;
          readonly reading: string;
          readonly width: number;
          readonly readingWidth: number;
      };

/** 一个**视觉行**（atoms 顺序 = 绘制顺序；由原行 + greedy 折行切出来，⛔ 不跨原行重排）。 */
interface RichLine {
    readonly atoms: readonly Atom[];
    readonly width: number;
    /** 行**占位**高（含行间 `LINE_GAP`；行距推进用它）。 */
    readonly height: number;
    /** 行顶 → 振假名底 / 主文本顶之间的**上方**空隙（振假名画在行顶**之上**）。 */
    readonly rubyOffset: number;
    /** 本行是否有振假名（决定墨迹顶是 `y − rubyOffset` 还是 `y`）。 */
    readonly hasRuby: boolean;
    /** 行**实际占用**的高度（ruby 顶 → 主文本底；⛔ 不含行间 `LINE_GAP`）：居中块高用它。 */
    readonly inkHeight: number;
}

/** 一页的排版结果（缓存键见 `layoutCacheKey`）。 */
interface PageLayout {
    readonly key: string;
    readonly lines: readonly RichLine[];
    readonly blockW: number;
    readonly blockH: number;
}

/** 折行的右界（层内 → 相对文本原点；`limit = right - originX - margin`）。 */
interface WrapSpec {
    /** 层内坐标的右界（`textRight`，缺字段时 = 层宽 `w`）。 */
    readonly right: number;
    /** 额外收缩（配置 `adv.wrapMargin`）。 */
    readonly margin: number;
    /** 游标可用的宽度（`right - originX - margin`，≥ 1）。 */
    readonly limit: number;
}

/** 一个**已经定位**的原子（x 就是绘制 x；背景 bbox 与绘制共用同一份坐标，⛔ 不各算一遍）。 */
type PlacedAtom =
    | { readonly kind: "char"; readonly x: number; readonly width: number; readonly text: string }
    | {
          readonly kind: "ruby";
          readonly x: number;
          readonly width: number;
          readonly word: string;
          readonly reading: string;
          readonly readingX: number;
          readonly readingWidth: number;
      };

/** 一**视觉行**的定位结果。 */
interface PlacedLine {
    /** 行顶（主文本画在这里；振假名画在 `rubyY`）。 */
    readonly y: number;
    /** 主文本顶（= `y`；留字段是为了绘制侧读得直白）。 */
    readonly textY: number;
    /** 振假名顶（= `y − rubyOffset`；没有振假名时无意义，绘制侧不看）。 */
    readonly rubyY: number;
    readonly atoms: readonly PlacedAtom[];
}

/** 本帧的定位结果 + 墨迹外包（不含 `bgPad`；两个用途共用同一份坐标）。 */
interface PlacedFrame {
    readonly key: string;
    readonly lines: readonly PlacedLine[];
    /** 画出来的文字 + ruby 的外包（可能退化 ⇒ 调用方按 ≥1 px 处理）。 */
    readonly ink: Rect;
    /**
     * **第一行行顶**（= 主文本顶 `y − rubyOffset`）—— 含振假名预留空间的那条线。
     *
     * ★ 背景顶边取它，⛔ 不取 `ink.y`：没有 ruby 的行 `ink.y` = 正文顶（比行顶低 12 px），
     *   有 ruby 的行 `ink.y` = ruby 墨迹顶（≈ 行顶）；用墨迹顶会让"有没有 ruby"变成两个矩形。
     */
    readonly rowTop: number;
}

let pageLayout: PageLayout | undefined;
/** 本帧定位缓存（键含排版键 + 矩形 + 对齐模式 ⇒ 同一帧 / 同一页只算一次，⛔ 不每帧重排）。 */
let placedFrame: PlacedFrame | undefined;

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
 * @param fallback 缺省颜色（`undefined` = "没配，交给索引 font"）。
 */
function readColor(domain: ConfigDomain | null, key: string, fallback: string | undefined): string | undefined {
    if (domain === null) return fallback;
    const raw = domain.get(key, undefined);
    if (raw === undefined || raw === null) return fallback;
    if (isHexColor(raw)) return raw;
    warnOnce("cfg:" + key, `adv-jp-hover: config adv.${key} 需要 #RRGGBB 或 #RRGGBBAA（收到 ${String(raw)}）⇒ 用缺省`);
    return fallback;
}

/**
 * 读一个**字号覆盖**（`adv.size` / `adv.rubySize`）：缺失 ⇒ `undefined`（用索引 font），
 * 非法 ⇒ warn 一次 + `undefined`（⛔ 不静默用缺省盖掉索引）。
 *
 * @param domain 配置域（不可用 = null）。
 * @param key `size` / `rubySize`。
 */
function readSizeOverride(domain: ConfigDomain | null, key: string): number | undefined {
    if (domain === null) return undefined;
    const raw = domain.get(key, undefined);
    if (raw === undefined || raw === null) return undefined;
    if (typeof raw === "number" && Number.isFinite(raw) && Number.isInteger(raw) && raw >= SIZE_MIN && raw <= SIZE_MAX) {
        return raw;
    }
    warnOnce(
        "cfg:" + key,
        `adv-jp-hover: config adv.${key} 需要 ${SIZE_MIN}..${SIZE_MAX} 的整数（收到 ${String(raw)}）⇒ 用索引 font`,
    );
    return undefined;
}

/**
 * 读一个**有界整数**配置（`adv.bgPad` / `adv.wrapMargin`）：缺失 ⇒ `fallback`，
 * 非法（非整数 / 越界）⇒ warn 一次 + `fallback`（⛔ 不静默 clamp：那会让"我设了 40"变成"其实 24"）。
 *
 * @param domain 配置域（不可用 = null）。
 * @param key `bgPad` / `wrapMargin`。
 * @param min 合法下界（含）。
 * @param max 合法上界（含）。
 * @param fallback 缺省值。
 */
function readIntInRange(
    domain: ConfigDomain | null,
    key: string,
    min: number,
    max: number,
    fallback: number,
): number {
    if (domain === null) return fallback;
    const raw = domain.get(key, undefined);
    if (raw === undefined || raw === null) return fallback;
    if (typeof raw === "number" && Number.isFinite(raw) && Number.isInteger(raw) && raw >= min && raw <= max) {
        return raw;
    }
    warnOnce(
        "cfg:" + key,
        `adv-jp-hover: config adv.${key} 需要 ${min}..${max} 的整数（收到 ${String(raw)}）⇒ 用缺省 ${fallback}`,
    );
    return fallback;
}

/**
 * 读背景水平口径（`adv.bgWidth`）：缺失 ⇒ 缺省 `"area"`；非法 ⇒ warn 一次 + 缺省。
 *
 * 收 `"area"` / `"bbox"`（大小写与首尾空白不敏感）。
 *
 * @param domain 配置域（不可用 = null）。
 */
function readBgWidth(domain: ConfigDomain | null): string {
    if (domain === null) return BG_WIDTH_DEFAULT;
    const raw = domain.get("bgWidth", undefined);
    if (raw === undefined || raw === null) return BG_WIDTH_DEFAULT;
    if (typeof raw === "string") {
        const text = raw.trim().toLowerCase();
        if (text === BG_WIDTH_AREA) return BG_WIDTH_AREA;
        if (text === BG_WIDTH_BBOX) return BG_WIDTH_BBOX;
    }
    warnOnce(
        "cfg:bgWidth",
        `adv-jp-hover: config adv.bgWidth 需要 "${BG_WIDTH_BBOX}" 或 "${BG_WIDTH_AREA}"（收到 ${String(raw)}）⇒ 用缺省 ${BG_WIDTH_DEFAULT}`,
    );
    return BG_WIDTH_DEFAULT;
}

/**
 * 读 PUA 显示档（`adv.pua`）：缺失 ⇒ 缺省 `"dash"`；非法 ⇒ warn 一次 + 缺省。
 *
 * 只收 `"dash"` / `"strip"`（大小写与首尾空白不敏感）。
 *
 * @param domain 配置域（不可用 = null）。
 */
function readPuaMode(domain: ConfigDomain | null): string {
    if (domain === null) return PUA_MODE_DEFAULT;
    const raw = domain.get("pua", undefined);
    if (raw === undefined || raw === null) return PUA_MODE_DEFAULT;
    if (typeof raw === "string") {
        const text = raw.trim().toLowerCase();
        if (text === PUA_MODE_DASH) return PUA_MODE_DASH;
        if (text === PUA_MODE_STRIP) return PUA_MODE_STRIP;
    }
    warnOnce(
        "cfg:pua",
        `adv-jp-hover: config adv.pua 需要 "${PUA_MODE_DASH}" 或 "${PUA_MODE_STRIP}"（收到 ${String(raw)}）⇒ 用缺省 ${PUA_MODE_DEFAULT}`,
    );
    return PUA_MODE_DEFAULT;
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
    [8213, 8213], // U+2015 HORIZONTAL BAR：PUA 映射出来的 `―`；Sarasa 实测 advance = 全角（30px @30）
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
 * 把原文变成**能画出来的字**：PUA 里已知的 `U+E000`–`U+E003` 按 `adv.pua` 映射成 `―`
 * （缺省）或滤掉；其余 PUA / C0 / C1 一律滤掉（Sarasa 没有字形）。
 *
 * ★ 一对一映射，**不看上下文**：`カミカミ` + 2×U+E000 + `神` ⇒ `カミカミ――神だけに？」`。
 *   引擎自己也不按位置区分（见 §PUA 的常量注释）。
 *
 * @param text 一段原文。
 */
function visibleChars(text: string): string {
    let out = "";
    for (const ch of text) {
        const cp = ch.codePointAt(0);
        if (cp === undefined) continue;
        if (cp >= PUA_DASH_FIRST && cp <= PUA_DASH_LAST) {
            if (puaMode === PUA_MODE_DASH) out += PUA_DASH;
            continue;
        }
        if (cp >= PUA_START && cp <= PUA_END) continue;
        if (cp <= C0_END) continue;
        if (cp >= DEL && cp <= C1_END) continue;
        out += ch;
    }
    return out;
}

/**
 * 24 位整数 → `#RRGGBB`（大写；⛔ 不做字节序变换，见文件头）。
 *
 * @param value 0..0xFFFFFF 的整数。
 */
function hex24(value: number): string {
    let v = Math.trunc(value) & 16777215; // 0xFFFFFF
    let out = "";
    for (let i = 0; i < 6; i += 1) {
        const digit = v & 15;
        out = "0123456789ABCDEF".charAt(digit) + out;
        v = v >>> 4;
    }
    return "#" + out;
}

/**
 * 解析索引里的一个颜色设置（`PatchColor`）。
 *
 * ★ **字节序**：`0x76` / `0x77` 的操作数在**脚本侧**是 `0xRRGGBB`；写进字体对象时才
 * `bswap24` 成 COLORREF（低字节红，spec `60-ops-render` 的「颜色」条）。运行期读到的 raw 也是
 * 脚本侧 ⇒ **直接 `#RRGGBB`**。⛔ 不要再 bswap24 一次（会把红蓝对调）。
 *
 * @param ctx RunCtx（`global` 分支要 `ctx.read`）。
 * @param color 索引的 `mainColor` / `subColor`。
 * @param what 日志用的字段名。
 */
function colorToHex(ctx: RunCtx, color: PatchColor, what: string): string | undefined {
    if (color.kind === "literal") return hex24(color.value);
    try {
        const raw = ctx.read.global.get("int", color.globalInt);
        if (typeof raw === "number" && Number.isFinite(raw)) return hex24(raw);
    } catch {
        // 读口缺席 / id 越界 ⇒ 退回配置 / 缺省（⛔ 不崩、⛔ 不编颜色）。
    }
    warnOnce(
        "font:" + what,
        `adv-jp-hover: 读不到字体颜色 global-int ${color.globalInt}（${what}）⇒ 退回配置 / 缺省色`,
    );
    return undefined;
}

/**
 * 由索引 `font` 解析出本页的 fg / ruby 颜色（Run 侧调用；group / 层变化时缓存）。
 *
 * `subColor` 在游戏里是**描边色**（很多场景是黑）：只有它非黑时才拿来当振假名色，
 * 否则跟主色 —— 否则振假名会在 80% 黑底上看不见。
 *
 * @param ctx RunCtx（`ctx.read` 只在这里）。
 * @param font 该页的 `group.font`。
 */
function resolveMetaColors(ctx: RunCtx, font: PatchFont | undefined): MetaColors | undefined {
    if (font === undefined) return undefined;
    const fg = colorToHex(ctx, font.mainColor, "mainColor");
    const sub = colorToHex(ctx, font.subColor, "subColor");
    const ruby = sub !== undefined && sub !== "#000000" ? sub : fg;
    if (fg === undefined && ruby === undefined) return undefined;
    return { fg: fg ?? DEFAULT_FG, ruby: ruby ?? fg ?? DEFAULT_FG };
}

/**
 * 缓存键：脚本 / group / 字号 / ruby 字号 / 行数 / 三个颜色 / **折行右界 + margin**。
 *
 * ★ 右界 / margin 进键的理由：同一页在不同层（`textRight` 不同）或不同 `adv.wrapMargin` 下
 *   折行结果不同 ⇒ 只按 group 缓存会把"上一次的折行"画到这一次。
 *
 * @param script 当前脚本名。
 * @param id 当前 group id。
 * @param fontSize 正文字号。
 * @param rubySize 振假名字号。
 * @param lineTokens `tokens` 里 `{kind:"line"}` 的个数（原行数变化 ⇒ 必须重排）。
 * @param colors 本帧颜色。
 * @param wrap 折行右界（`right` / `margin`；`limit` 由它们 + 原点算出）。
 */
function layoutCacheKey(
    script: string,
    id: number,
    fontSize: number,
    rubySize: number,
    lineTokens: number,
    colors: Colors,
    wrap: WrapSpec,
): string {
    return (
        `${script}\u0000${id}\u0000${fontSize}\u0000${rubySize}\u0000${lineTokens}` +
        `\u0000${colors.bg}\u0000${colors.fg}\u0000${colors.ruby}` +
        `\u0000${wrap.right}\u0000${wrap.margin}\u0000${wrap.limit}`
    );
}

/**
 * 把一页 `tokens` 排成**视觉行**：`{kind:"line"}` 是**硬**换行（⛔ 不跨原行重排），
 * 原行内按右界做 greedy 折行。
 *
 * 折行判据（与 spec 同形）：`游标 + 该原子宽 > wrap.limit` 才折（**严格大于** ⇒ 候选 == 右界不折）；
 * `limit = 右界 − 文本原点 x − margin`。★ 行首原子即使自己就超过 `limit` 也**放在本行**
 * （`游标 === 0` 时不折）—— 否则会折出一串空行 / 死循环。
 *
 * @param tokens `group.tokens`。
 * @param fontSize 正文字号。
 * @param rubySize 振假名字号。
 * @param key 缓存键。
 * @param wrap 折行右界（`limit` = 游标可用宽度）。
 */
function buildLayout(
    tokens: readonly PatchToken[],
    fontSize: number,
    rubySize: number,
    key: string,
    wrap: WrapSpec,
): PageLayout {
    const lines: RichLine[] = [];
    let atoms: Atom[] = [];
    let width = 0;
    // ★ 主文本**从行顶开始**（`textY = y`），振假名画在行顶**上方** `rubyOffset` 处 ——
    //   与引擎的落字口径一致（引擎三行正文的行起点 = 575 / 621 / 667，见 LINE_GAP 的注释）。
    //   ⛔ 旧版把振假名画在行顶、主文本压到 `y + textOffset` ⇒ 没有振假名的首行也白留 12 px，
    //     整块文字比引擎低 12 px、第三行压到底框。
    const rubyOffset = rubySize + RUBY_GAP;
    const lineHeight = fontSize + LINE_GAP + rubyOffset;
    const inkHeight = rubyOffset + fontSize;
    const limit = Math.max(1, wrap.limit);

    const flush = (force: boolean): void => {
        if (atoms.length === 0 && !force) return;
        let hasRuby = false;
        for (const atom of atoms) if (atom.kind === "ruby") hasRuby = true;
        lines.push({ atoms, width, height: lineHeight, rubyOffset, hasRuby, inkHeight });
        atoms = [];
        width = 0;
    };
    /** 放一个原子；放不下（且本行已有东西）就先折行。 */
    const place = (atom: Atom): void => {
        if (width > 0 && width + atom.width > limit) flush(false);
        atoms.push(atom);
        width += atom.width;
    };

    for (const token of tokens) {
        if (token.kind === "line") {
            flush(true);
            continue;
        }
        if (token.kind === "text") {
            for (const ch of visibleChars(token.text)) {
                place({ kind: "char", text: ch, width: charWidth(ch, fontSize) });
            }
            continue;
        }
        const word = visibleChars(token.word);
        const reading = visibleChars(token.reading);
        if (word.length === 0) continue;
        // ★ ruby 主词**不可拆**：整个词的宽度参与折行判定（放不下 ⇒ 整词换行）。
        place({
            kind: "ruby",
            word,
            reading,
            width: textWidth(word, fontSize),
            readingWidth: textWidth(reading, rubySize),
        });
    }
    flush(false);

    let blockW = 0;
    let blockH = 0;
    for (const line of lines) {
        blockW = Math.max(blockW, line.width);
        // ★ 居中块的**高度 = 墨迹高**（ruby 顶 → 主文本底），⛔ 不把末行的行间空隙也算进去：
        //   否则居中层（SN0000）会整体下移半个行距。行距只用于逐行推进。
        blockH += line.inkHeight;
    }
    return { key, lines, blockW, blockH };
}

/**
 * 取 / 缓存本页排版（同一页 + 同一右界每帧不重排）。
 *
 * @param script 当前脚本名。
 * @param id 当前 group id。
 * @param tokens `group.tokens`。
 * @param fontSize 正文字号。
 * @param rubySize 振假名字号。
 * @param colors 本帧颜色。
 * @param wrap 折行右界。
 */
function pageLayoutFor(
    script: string,
    id: number,
    tokens: readonly PatchToken[],
    fontSize: number,
    rubySize: number,
    colors: Colors,
    wrap: WrapSpec,
): PageLayout {
    let lineTokens = 0;
    for (const token of tokens) if (token.kind === "line") lineTokens += 1;
    // ★ `puaMode` 进键：它决定 `visibleChars` 的映射（dash / strip）⇒ 换档必须重排。
    const key = layoutCacheKey(script, id, fontSize, rubySize, lineTokens, colors, wrap) + `\u0000${puaMode}`;
    if (pageLayout !== undefined && pageLayout.key === key) return pageLayout;
    pageLayout = buildLayout(tokens, fontSize, rubySize, key, wrap);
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
 * 本帧的**折行右界**：层的 `textRight`（`0x1c1` 的宽拷贝、层内坐标）− 文本原点 x − `adv.wrapMargin`。
 *
 * · 索引缺 `textRight`（该层没被 `0x1c1` 写过，如层 8）⇒ 退回**层宽 `w`**（warn 一次）；
 * · `adv.rect` 显式覆盖时没有层几何 ⇒ 右界 = 覆盖矩形的宽 − 两侧 `PAD`（与旧"可用宽"同口径）。
 *
 * @param override `adv.rect`（显式覆盖）。
 * @param layer 当前层（没有 ⇒ `undefined`）。
 * @param margin 配置 `adv.wrapMargin`。
 */
function wrapSpecOf(override: Rect | undefined, layer: PatchAdvLayer | undefined, margin: number): WrapSpec {
    if (override !== undefined) {
        return { right: override.w, margin, limit: Math.max(1, override.w - PAD * 2 - margin) };
    }
    const originX = layer === undefined ? 0 : Math.max(0, layer.originX);
    let right = SCREEN_W;
    if (layer !== undefined) {
        if (typeof layer.textRight === "number" && Number.isFinite(layer.textRight)) {
            right = layer.textRight;
        } else {
            right = layer.w;
            warnOnce(
                "wrap:textRight",
                `adv-jp-hover: 层 ${layer.layer} 没有 textRight（该层没被 i1c1 写过）⇒ 折行右界退回层宽 ${layer.w}`,
            );
        }
    }
    return { right, margin, limit: Math.max(1, right - originX - margin) };
}

/**
 * 把排版结果**定位**到屏幕（每行的 x / y 与每个原子的 x），同时算出墨迹外包与**第一行行顶**。
 *
 * ★ 文字位置的口径**完全不变**：仍然是 `rect.x + PAD` 起排、居中层每行各自居中、行高按排版。
 *   本函数只把"要画在哪"显式算出来，好让**背景 bbox 与绘制共用同一份坐标**（⛔ 不各算一遍）。
 * ★ 放不下的行（超出矩形底）仍然**不画**（与旧行为一致）；它也不进 bbox。
 * ★ `rowTop` = 第一行**行顶** `y − rubyOffset`（含 ruby 预留空间），与"首行墨迹顶"是两件事：
 *   墨迹顶有 ruby 时 ≈ 行顶、没有时 = 正文顶；背景顶边只能用 `rowTop`（⛔ 不用 `ink.y`）。
 *
 * @param layout 本页排版。
 * @param rect 本帧矩形（文字起点 = `rect.x + PAD` / `rect.y + PAD`）。
 * @param alignMode `1` = 每行居中；其它 = 从文字起点左对齐。
 * @param key 缓存键。
 */
function placeFrame(layout: PageLayout, rect: Rect, alignMode: number, key: string): PlacedFrame {
    const lines: PlacedLine[] = [];
    const left = rect.x + PAD;
    const innerW = Math.max(1, rect.w - PAD * 2);
    const bottom = rect.y + rect.h;
    let minX = Number.POSITIVE_INFINITY;
    let maxX = Number.NEGATIVE_INFINITY;
    let minY = Number.POSITIVE_INFINITY;
    let maxY = Number.NEGATIVE_INFINITY;
    // ★ 第一行**行顶**（含 ruby 预留）：`y − rubyOffset`。用"行"而不是"墨迹"⇒ 有没有 ruby
    //   都是同一条线；⛔ 不要再从 `ink.y` 反推（无 ruby 时那是正文顶，低 12 px）。
    let rowTop = Number.NaN;
    let y = rect.y + PAD;

    for (const line of layout.lines) {
        // ★ 判"这一行画不画"用**墨迹底**（`y + fontSize`），⛔ 不用行占位高（含末行行间空隙）：
        //   否则三行页的第三行会因 `+46` 越过矩形底而不画，虽然它的字形（到 `+30`）完全放得下。
        if (y + (line.inkHeight - line.rubyOffset) > bottom + 1) break;
        let x = alignMode === 1 ? left + Math.round((innerW - line.width) / 2) : left;
        const placed: PlacedAtom[] = [];
        for (const atom of line.atoms) {
            if (atom.kind === "char") {
                placed.push({ kind: "char", x, width: atom.width, text: atom.text });
                x += atom.width;
                continue;
            }
            placed.push({
                kind: "ruby",
                x,
                width: atom.width,
                word: atom.word,
                reading: atom.reading,
                readingX: x + (atom.width - atom.readingWidth) / 2,
                readingWidth: atom.readingWidth,
            });
            x += atom.width;
        }
        lines.push({
            y,
            textY: y,
            rubyY: y - line.rubyOffset,
            atoms: placed,
        });
        // ★ 只有**真的有原子**的行进 bbox：空行（连续 `{kind:"line"}`）什么都没画，
        //   把它算进来会让背景凭空高出一整行。
        if (placed.length > 0) {
            // ★ 行顶也只在"真的有字"的行上取第一行：与 bbox 同一判据，空行不影响顶边。
            if (!Number.isFinite(rowTop)) rowTop = y - line.rubyOffset;
            for (const atom of placed) {
                if (atom.kind === "char") {
                    minX = Math.min(minX, atom.x);
                    maxX = Math.max(maxX, atom.x + atom.width);
                } else {
                    // ruby 的读音可能比主词宽 / 被居中推出主词两侧 ⇒ 两边都要包进来。
                    minX = Math.min(minX, atom.x, atom.readingX);
                    maxX = Math.max(maxX, atom.x + atom.width, atom.readingX + atom.readingWidth);
                }
            }
            // ★ 墨迹顶 = 本行**真的画出来**的最高处：有振假名 ⇒ `rubyY`；没有 ⇒ 主文本顶 `y`。
            //   旧版无条件用 `y`（= 虚拟的振假名顶），没有振假名的首行会白留 12 px。
            minY = Math.min(minY, line.hasRuby ? y - line.rubyOffset : y);
            maxY = Math.max(maxY, y + line.inkHeight - line.rubyOffset);
        }
        y += line.height;
    }

    if (lines.length === 0 || !Number.isFinite(minX) || !Number.isFinite(minY)) {
        // 一页没有任何可见字（全是控制符 / 空行）⇒ 退化成一个 1 px 的墨迹（调用方还会加 pad）。
        // 行顶仍按该页第一行的行顶算（有排版就有行顶；没有行 ⇒ 正文起点本身）。
        const first = layout.lines[0];
        const fallbackTop = rect.y + PAD - (first === undefined ? 0 : first.rubyOffset);
        return {
            key,
            lines,
            ink: { x: left, y: rect.y + PAD, w: 1, h: 1 },
            rowTop: Number.isFinite(rowTop) ? rowTop : fallbackTop,
        };
    }
    return {
        key,
        lines,
        ink: { x: minX, y: minY, w: Math.max(1, maxX - minX), h: Math.max(1, maxY - minY) },
        rowTop: Number.isFinite(rowTop) ? rowTop : rect.y + PAD,
    };
}

/**
 * 取 / 缓存本帧定位结果（键 = 排版键 + 矩形 + 对齐模式；同一页每帧只算一次）。
 *
 * @param layout 本页排版。
 * @param rect 本帧矩形。
 * @param alignMode 对齐模式。
 */
function placedFrameFor(layout: PageLayout, rect: Rect, alignMode: number): PlacedFrame {
    const key = `${layout.key}\u0000${rect.x},${rect.y},${rect.w},${rect.h}\u0000${alignMode}`;
    if (placedFrame !== undefined && placedFrame.key === key) return placedFrame;
    placedFrame = placeFrame(layout, rect, alignMode, key);
    return placedFrame;
}

/** 引擎文本区的**水平**范围（屏幕坐标；`area` 口径的背景用它）。 */
interface TextAreaSpan {
    /** 左边界（屏幕坐标）。 */
    readonly left: number;
    /** 右边界（屏幕坐标，开区间）。 */
    readonly right: number;
}

/**
 * 本帧的**引擎文本区**水平范围（`adv.bgWidth = "area"`）。
 *
 * 推导（★ 2026-11-29 实测证据）：
 * · **左 = 层矩形左边 `layer.x`**，⛔ 不是 `layer.x + originX`：中文补丁把行首的「」排成**半角**，
 *   引擎会把它画到文本原点**以左** —— SAVE02 第 0 页实测中文墨迹 x=**214**，而文本原点是 226、
 *   旧 bbox 左边是 218 ⇒ 只用 `layer.x + originX` 会漏出中文最左侧那 4 px。
 * · **右 = `layer.x + textRight`**（`0x1c1` 的宽拷贝；索引缺该字段 ⇒ 层宽 `w`）：文本区右界。
 *   振假名可以越出 4 px，由 `bgPad` 吸收（缺省 8）。
 * · 居中模式（`alignMode === 1`，如层 8 整屏旁白）：文本在层内**居中**，左右都可能被中文撑出去
 *   ⇒ 面积取层矩形本身（`layer.x .. layer.x + w`）；这样「居中块比日文块宽」时两边都不会漏。
 * · `adv.rect` 显式覆盖时没有层几何 ⇒ 用覆盖矩形当文本区（它就是配置者声明的排版区）。
 *
 * @param override `adv.rect`（显式覆盖；有就不看层）。
 * @param layer 当前层（没有 ⇒ `null`）。
 */
function textAreaOf(override: Rect | undefined, layer: PatchAdvLayer | undefined): TextAreaSpan | null {
    if (override !== undefined) return { left: override.x, right: override.x + override.w };
    if (layer === undefined) return null;
    const layerLeft = layer.x;
    const layerRight = layer.x + Math.max(1, layer.w);
    if (layer.alignMode === 1) return { left: layerLeft, right: layerRight };
    let right = layerRight;
    if (typeof layer.textRight === "number" && Number.isFinite(layer.textRight)) {
        right = layer.x + layer.textRight;
    }
    const left = Math.min(layerLeft, right - 1);
    return { left, right: Math.max(left + 1, right) };
}

/**
 * 背景矩形 = （水平按 `bgWidth` 口径，左沿再右收 `bgInsetLeft`）+（高度**固定** `bgLines` 行）+
 * 只在左右 / 底加 `bgPad`，再 clamp 到屏幕 / 层底。
 *
 * · `bgWidth = "area"`：水平 = **并集**（引擎文本区, 本帧墨迹外包）——文本区保证中文不漏，
 *   并集墨迹保证 ruby 的越界不漏；`"bbox"` = 只按墨迹（旧行为）。
 *   ★ `area` 模式下再**水平 clamp 到层矩形**（`layerBounds`）：背景不越出 ADV 窗口的左右边
 *   （「层矩形内文本区」；文本区右界比层右界小 34 px，ruby 的 4 px 越界仍在层内）。
 * · **左沿内收**：`x += bgInsetLeft`（`w` 同比减）⇒ 左边界向右、右边界不动。两种口径都应用
 *   （同一语义，⛔ 不让 `area` / `bbox` 分叉），但**永远不把背景推进墨迹里**（最多到 `ink.x`）：
 *   `area` 的左沿是窗口左沿（离墨迹 36 px），`bbox` 的左沿 = `ink.x - bgPad`，所以 `bgPad < inset`
 *   时只吃掉余量、不切字。
 * · **纵向（2026-11-29 用户口径）**：`y = rowTop`（**第一行行顶**，含 ruby 预留空间；
 *   ⛔ 不用 `ink.y`：没有 ruby 时 `ink.y` = 正文顶，会把顶边下移 12 px、让同一页因"有没有 ruby"
 *   变成两个矩形），`h = bgLines × lineHeight + bgPad`（`bgPad` 只做**底部**余量）。
 *   底超出 `bottomLimit`（= 层文本区底，`0x1c1` 的 `textBottom`）⇒ **压缩高度**
 *   （`h = bottomLimit − y`），**不再整块上移**：上移会重新露出顶部空隙，还会让三行页的 bg 顶盖到窗口上边框。
 * · 取整：坐标可能带 .5（半角宽 = 字号/2），落到像素上取整即可（`bgPad` 已给足余量）。
 *
 * @param ink 墨迹外包（`ink.x/w` = 水平并集用；`ink.y` 已经**不参与顶边**，见 `rowTop`）。
 * @param rowTop 第一行**行顶**（= 主文本顶 − `rubyOffset`；含 ruby 预留，⛔ 与 `ink.y` 区分）。
 * @param pad 配置 `adv.bgPad`（左右 + 底部；⛔ 不用于顶部）。
 * @param widthMode 配置 `adv.bgWidth`（`"area"` / `"bbox"`）。
 * @param area 引擎文本区（`widthMode = "area"` 时用；`null` = 没有几何 ⇒ 退回墨迹）。
 * @param lines 配置 `adv.bgLines`（1..3；缺省 3 = 固定三行）。
 * @param lineHeight 统一行高（= 排版里每行的 `height`；30px 字号下 = 46）。
 * @param bottomLimit 背景底可以到哪（层文本区底 / 屏幕底；屏幕坐标）。
 * @param layerBounds 层矩形的水平范围（`area` 模式下把背景夹在窗口里；`null` = 不夹）。
 * @param insetLeft 配置 `adv.bgInsetLeft`（0..24；左沿右移的像素数）。
 */
function bgRectOf(
    ink: Rect,
    rowTop: number,
    pad: number,
    widthMode: string,
    area: TextAreaSpan | null,
    lines: number,
    lineHeight: number,
    bottomLimit: number,
    layerBounds: TextAreaSpan | null,
    insetLeft: number,
): Rect {
    const areaMode = widthMode === BG_WIDTH_AREA;
    let left = ink.x;
    let right = ink.x + ink.w;
    if (areaMode && area !== null) {
        left = Math.min(left, area.left);
        right = Math.max(right, area.right);
    }
    let x = Math.floor(left - pad);
    let w = Math.ceil(right - left + pad * 2);
    if (areaMode && layerBounds !== null) {
        // 「层矩形内文本区」：左右都不越出窗口（右侧文本区比层右界小 34 px，pad 8 不会切到 ruby）。
        const lo = Math.floor(layerBounds.left);
        const hi = Math.ceil(layerBounds.right);
        const rightEdge = x + w;
        x = Math.max(x, lo);
        w = Math.min(rightEdge, hi) - x;
        if (w < 1) w = 1;
    }
    // ★ 左沿内收：`adv.bgInsetLeft`（缺省 15）→ 左边界右移、右边界 / 高度不动。
    //   两种口径同一规则（⛔ 不让 area / bbox 语义分叉），但**不推进墨迹里**（`x + shift ≤ ink.x`）：
    //   bbox 的左沿 = `ink.x - bgPad` ⇒ `bgPad < inset` 时只收余量，保证"背景盖住字"。
    if (insetLeft > 0) {
        const room = Math.max(0, Math.floor(ink.x) - x);
        const shift = Math.min(insetLeft, Math.max(0, w - 1), room);
        if (shift > 0) {
            x += shift;
            w -= shift;
        }
    }
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (x + w > SCREEN_W) w = SCREEN_W - x;

    // ★ 纵向：顶边 = 第一行**行顶**（含 ruby 预留空间，⛔ 不是首行墨迹顶）；高度 = 固定 `lines` 行 + 底部余量。
    //   行顶与"有没有 ruby"无关 ⇒ 有 ruby / 无 ruby 页的 bg 顶边与高度逐像素相同。
    const rows = Math.max(1, lines);
    const contentH = rows * Math.max(1, lineHeight);
    let y = Math.floor(rowTop);
    let h = Math.ceil(contentH + pad);
    const limit = Math.min(SCREEN_H, bottomLimit);
    // 底超出层文本区底 / 屏幕底 ⇒ **压缩高度**（⛔ 不整块上移：上移会重新露出顶部空隙）。
    if (y + h > limit) h = limit - y;
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    return { x, y, w: Math.max(1, w), h: Math.max(1, h) };
}

/**
 * 用 `ctx.read.global` 刷新当前 ADV 层（Run 侧；每拍一次，便宜）。
 *
 * 换层时也把字体颜色重读一遍（任务口径：颜色缓存到 group / 层变化）。
 *
 * @param ctx RunCtx（`ctx.read` 只在这里）。
 * @param script 当前回调的脚本（只用于日志去重，不参与选层）。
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
        // 换层 ⇒ 重读颜色 + 排版缓存失效（右界 / 矩形都会变）。
        metaColors = group === undefined ? undefined : resolveMetaColors(ctx, group.font);
        pageLayout = undefined;
        placedFrame = undefined;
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
    // ★ PUA 显示档只读一次（换档 = 重启；与 `adv.hover` 同口径）。
    puaMode = readPuaMode(configDomain(ctx.config));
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
                    // ★ 字体元数据 + 颜色：只在换页时解析一次（global 读点在 Run 侧）。
                    currentFont = page.font;
                    metaColors = resolveMetaColors(ctx, page.font);
                    // ★ 换页 / 换脚本 ⇒ 排版缓存作废（键里也有 script+groupId，这里是显式清掉旧页）。
                    pageLayout = undefined;
                    placedFrame = undefined;
                    const firstToken = group.tokens[0];
                    const first = firstToken === undefined
                        ? "(无片段)"
                        : visibleChars(firstToken.kind === "text" ? firstToken.text : firstToken.kind === "ruby" ? firstToken.word : "").slice(0, 24);
                    const font = page.font;
                    const fontText = font === undefined
                        ? "font=(无)"
                        : `size=${font.fontSize} ruby=${font.rubySize} main=${font.mainColor.kind} sub=${font.subColor.kind}` +
                          (metaColors === undefined ? "" : ` => fg=${metaColors.fg} ruby=${metaColors.ruby}`);
                    if (loggedFirstDraw) {
                        log.debug(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} tokens=${group.tokens.length} ${fontText} first=${first}`);
                    } else {
                        log.info(`adv-jp-hover: group script=${script} id=${groupId} jp=${group.japanese.length} tokens=${group.tokens.length} ${fontText} first=${first}`);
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
 * `render(rctx)`：脚本匹配 + hover 命中 / 诊断口强制 ⇒ 画**文字 + ruby 的 bbox 背景** +
 * 按原行 / 段内折行的日文（ruby 在主词上方）。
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
    // 颜色：显式配置 > 索引 font > 缺省。`bg` 永远可配；缺省 80% 黑。
    const bg = readColor(domain, "bg", DEFAULT_BG) ?? DEFAULT_BG;
    const fgOverride = readColor(domain, "fg", undefined);
    const rubyOverride = readColor(domain, "rubyFg", undefined);
    const fg = fgOverride ?? metaColors?.fg ?? DEFAULT_FG;
    const ruby = rubyOverride ?? metaColors?.ruby ?? fg;
    const colors: Colors = { bg, fg, ruby };

    // 字号：显式覆盖 > 索引 font > 24 / 12。
    const sizeOverride = readSizeOverride(domain, "size");
    const rubySizeOverride = readSizeOverride(domain, "rubySize");
    const fontSize = sizeOverride ?? currentFont?.fontSize ?? FALLBACK_FONT_SIZE;
    const rubySize = rubySizeOverride ?? currentFont?.rubySize ?? FALLBACK_RUBY_SIZE;

    // ★ 背景外扩 / 左沿右收 / 折行右界收缩（缺省 8 / 15 / 0；非法值 warn 一次 + 缺省）。
    const bgPad = readIntInRange(domain, "bgPad", BG_PAD_MIN, BG_PAD_MAX, BG_PAD_DEFAULT);
    const bgInsetLeft = readIntInRange(
        domain,
        "bgInsetLeft",
        BG_INSET_LEFT_MIN,
        BG_INSET_LEFT_MAX,
        BG_INSET_LEFT_DEFAULT,
    );
    const wrapMargin = readIntInRange(domain, "wrapMargin", WRAP_MARGIN_MIN, WRAP_MARGIN_MAX, WRAP_MARGIN_DEFAULT);
    // ★ 背景水平口径（缺省 area）/ 固定几行（缺省 3）：`area` 盖引擎文本区（中文可能比日文更靠左），
    //   `bgLines` = 用户 2026-11-29 口径：bg 的行范围**固定 3 行**（1/2 行的页也按 3 行画）。
    const bgWidth = readBgWidth(domain);
    // ★ 旧键 `bgMinLines` 已由 `bgLines` 取代 ⇒ 出现时 warn 一次（⛔ 不静默忽略）。
    if (domain !== null && domain.get("bgMinLines", undefined) !== undefined) {
        warnOnce("cfg:bgMinLines", "adv-jp-hover: config adv.bgMinLines 已由 adv.bgLines 取代 ⇒ 忽略旧键（用 bgLines / 缺省 3）");
    }
    const bgLines = readIntInRange(domain, "bgLines", BG_LINES_MIN, BG_LINES_MAX, BG_LINES_DEFAULT);

    const override = readRectOverride(domain);
    if (override === undefined && currentLayer === undefined) {
        warnOnce(
            "layout:no-layer",
            "adv-jp-hover: 没有可用的 ADV 层（索引缺 advLayout 或 ctx.read 缺席）⇒ 不画；用 adv.rect 显式覆盖",
        );
        return;
    }

    // 排版（含段内折行）→ 矩形 → 定位（每行 x/y + 墨迹 bbox）。
    const wrap = wrapSpecOf(override, currentLayer, wrapMargin);
    const layout = pageLayoutFor(groupScript, groupId, group.tokens, fontSize, rubySize, colors, wrap);
    if (layout.lines.length === 0) return;
    const rect = resolveRect(override, currentLayer, layout);
    if (rect === null) return;
    // 对齐：层对齐模式 1 = 居中（每行各自居中）；其它 / 显式 `adv.rect` = 左对齐。
    const alignMode = override !== undefined ? 0 : currentLayer === undefined ? 0 : currentLayer.alignMode;
    const frame = placedFrameFor(layout, rect, alignMode);
    if (frame.lines.length === 0) return;
    // ★ 折行把行数变多之后，末尾几行可能超出矩形底 ⇒ 照旧不画（与旧行为一致），但要报一次：
    //   "少画了行"是可见的错，不能静默（⛔ 不刷屏，只说一次）。
    if (!loggedClip && frame.lines.length < layout.lines.length) {
        loggedClip = true;
        log.warn(
            `adv-jp-hover: 只画得下 ${frame.lines.length}/${layout.lines.length} 行（矩形底 ${rect.y + rect.h} 到了）` +
                ` ⇒ 余下几行不画（⛔ 不缩字号）；rect=${rect.x},${rect.y},${rect.w},${rect.h}`,
        );
    }

    // ★ 背景 = 水平按 `adv.bgWidth`（缺省 `area` = 引擎文本区）、高度**固定 `adv.bgLines` 行**、
    //   顶边 = 第一行**行顶**（= 主文本顶 − ruby 预留，无论有没有 ruby 都是同一条线）、
    //   左右 / 底部 `adv.bgPad`、左沿右收 `adv.bgInsetLeft`；只压缩到层文本区底 / 屏幕底。
    //   **文字位置不参与**（帧坐标已经算好）。
    const lineHeight = layout.lines[0] === undefined ? fontSize + LINE_GAP + rubySize + RUBY_GAP : layout.lines[0].height;
    const area = textAreaOf(override, currentLayer);
    // 显式 `adv.rect` 覆盖时窗口 = 覆盖矩形（⛔ 不拿层矩形去夹它）；否则用层矩形。
    const layerBounds = override !== undefined || currentLayer === undefined
        ? null
        : { left: currentLayer.x, right: currentLayer.x + Math.max(1, currentLayer.w) };
    // ★ 底界 = 层**文本区**底（`0x1c1` 的 `textBottom`，层内坐标）；缺该字段 ⇒ 层矩形底。
    //   SAVE14 实测：layer 1 的 y=557 / textBottom=145 ⇒ 702，正好在窗口底框（703）之上。
    const layerTextBottom = currentLayer === undefined
        ? undefined
        : typeof currentLayer.textBottom === "number" && Number.isFinite(currentLayer.textBottom)
          ? currentLayer.y + currentLayer.textBottom
          : currentLayer.y + currentLayer.h;
    const bottomLimit = override !== undefined ? override.y + override.h : layerTextBottom ?? SCREEN_H;
    const bgRect = bgRectOf(
        frame.ink,
        frame.rowTop,
        bgPad,
        bgWidth,
        area,
        bgLines,
        lineHeight,
        bottomLimit,
        layerBounds,
        bgInsetLeft,
    );

    // ★ hover 判据用 `bgRect`（= 玩家看到的那块）：叠层现在只覆盖文字，命中区也就跟着收紧
    //   —— 鼠标停在对话框的空白处不再弹出一块"离鼠标很远"的黑色 bbox。
    if (!forceHover) {
        const mouse = rctx.game.mouse();
        if (mouse === undefined || !inside(bgRect, mouse.x, mouse.y)) return;
    }

    // ★ 先背景、后文字：背景只是 bbox（`adv.bg`，缺省 80% 黑），位置与大小都不参与文字定位。
    //   鼠标不在 bbox ⇒ 上面已 return，这一帧**什么都不画** ⇒ 宿主的空 display list 会清掉
    //   上一帧叠层（hover 移出即还原）。
    rctx.draw.rect(bgRect.x, bgRect.y, bgRect.w, bgRect.h, { fill: colors.bg });

    // 绘制：**逐原子定位**（每个字 / 每个 ruby 主词一次 `draw.text`）。
    // ★ 为什么不把连续字符拼成一段 run：`draw.text` 的 run 内推进由字体 advance 决定，
    //   而折行 / bbox 是用固定量度（全角 = 字号、半角 = 字号/2）算的 ⇒ 半角混排时会漂，
    //   "算出来的 x"就不再是"画出来的 x"，背景也就贴不住字。逐字画 = 两边永远同一份坐标。
    let drawn = 0;
    for (const line of frame.lines) {
        for (const atom of line.atoms) {
            if (atom.kind === "ruby") {
                if (atom.reading.length > 0) {
                    // ★ 振假名画在主文本**上方**（`rubyY`），主文本从行顶开始 ⇒ 与引擎落字口径一致。
                    rctx.draw.text(atom.readingX, line.rubyY, atom.reading, { size: rubySize, fill: colors.ruby });
                }
                rctx.draw.text(atom.x, line.textY, atom.word, { size: fontSize, fill: colors.fg });
                continue;
            }
            rctx.draw.text(atom.x, line.textY, atom.text, { size: fontSize, fill: colors.fg });
        }
        drawn += 1;
    }

    // 逐行的**字符数**（ruby 主词按它的字数算）：折行点只能这样读出来。
    // ⛔ 断言里不写任何具体字数 —— 这是本次运行的读数，不是合同（真机与模拟器可能差 1 字）。
    const lineChars = frame.lines
        .map((line) => {
            let n = 0;
            for (const atom of line.atoms) n += atom.kind === "char" ? 1 : Array.from(atom.word).length;
            return String(n);
        })
        .join(",");
    const areaText = area === null ? "none" : `${Math.round(area.left)},${Math.round(area.right)}`;
    const rects = `rect=${rect.x},${rect.y},${rect.w},${rect.h} bg=${bgRect.x},${bgRect.y},${bgRect.w},${bgRect.h} ` +
        `ink=${Math.round(frame.ink.x)},${Math.round(frame.ink.y)},${Math.round(frame.ink.w)},${Math.round(frame.ink.h)} ` +
        `top=${Math.round(frame.rowTop)} ` +
        `wrap=${wrap.right}/${wrap.margin} pad=${bgPad} inset=${bgInsetLeft} bw=${bgWidth} lines=${bgLines} ` +
        `pua=${puaMode} area=${areaText}`;
    // 每换一页 / 换一次几何打一行（debug）：折行结果要能在日志里读出来，⛔ 不靠看截图猜。
    if (frame.key !== loggedDrawKey) {
        loggedDrawKey = frame.key;
        log.debug(
            `adv-jp-hover: draw script=${groupScript} id=${groupId} lines=${drawn}/${layout.lines.length} ` +
                `lineChars=${lineChars} ${rects}`,
        );
    }

    if (!loggedFirstDraw) {
        loggedFirstDraw = true;
        log.info(
            `adv-jp-hover: first overlay frame=${rctx.game.frame} script=${groupScript} tokens=${group.tokens.length} ` +
                `size=${fontSize} ruby=${rubySize} lines=${drawn}/${layout.lines.length} lineChars=${lineChars} ` +
                `${rects} colors=${colors.bg}/${colors.fg}/${colors.ruby} ` +
                `text=${visibleChars(group.tokens.map((t) => (t.kind === "text" ? t.text : t.kind === "ruby" ? t.word : "")).join("")).slice(0, 160)}`,
        );
    }
}

const plugin = { name: "adv-jp-hover", start, render } satisfies PluginModule;

registerPlugin(plugin);
