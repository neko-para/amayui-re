// 合同 — plugin API v2（最终形态；v1 兼容层已于 2026-11-28 删除）。
// 模块 specifier: "@amayui/lift-plugin"。
// ★ 插件文件 = ES module，**在模块顶层**调宿主注入的全局：
//     registerPlugin({ name: "adv-jp-hover", start(ctx) {…}, render(rctx) {…} });
//   ⛔ **没有 default export 入口约定**；依赖 = 普通 ESM `import`（JS 去重 / 求值顺序）。
//   `onTrigger` / `initialState` 装载期即报错。
//
// 核心语义（先读这 7 条）：
// 1. `start(ctx)` 只做注册；Run 的存活 = 没有待推的异步工作（task / once / waitAny / delay / at）。
// 2. `ctx.at` / `ctx.once` / `ctx.task` / `ctx.delay` / `ctx.waitAny` / `ctx.off` / `ctx.finish` /
//    `ctx.quit` / `ctx.exit` / `ctx.fail` / `ctx.profile` / `ctx.config` / `ctx.appdata` 的入口是 **Run 侧入口**
//    （Run 回调 / task continuation / 泵）；render 里 TypeError。
// 3. 指令点回调 / `once` 的 resolve 给一个 `Tick`：`now` / `local` / `edit` / `input` / `patch`。
//    Tick 只在产生它的那次入口内有效（跨入口 `local`/`edit`/`input`/`patch` ⇒ stale_tick）。
// 4. guest 写只走 `Tick`：`tick.edit` / `tick.input` / `tick.patch`（RunCtx 没有 `edit` / `input`；
//    render 里也不做 guest 写）。
// 5. `ctx.fail` = 当前 Run 失败；`ctx.finish` = 结束 Run + 记 exit（**不改进程 exit**）；
//    `ctx.quit` = 请求宿主停机（无 verdict）；`ctx.exit(code)` = 结束 Run + 停宿主（code 定 verdict）。
// 6. `render(rctx)` 只画：`rctx = { draw, ui, config, game }`（⛔ 没有 read/log/profile/params）。
// 7. 日志：全局 `log.info/warn/error/debug`（`ctx.log` / `tick.log` 已删除）。
declare module "@amayui/lift-plugin" {
    export type GlobalKind = "int" | "uint" | "float" | "string";
    export type GlobalValue<K extends GlobalKind = GlobalKind> = K extends "string" ? string : number;

    /** Edit/Input 的即时回执；Edit 立即 applied，Input 只有 queued。 */
    export interface Receipt {
        readonly accepted: boolean;
        readonly queued: boolean;
        readonly applied: boolean;
        readonly code?: string;
        readonly seq?: number;
    }

    /** Input 回执带 id；后续用 `input.status(id)` 查完成。 */
    export interface InputReceipt extends Receipt {
        readonly id: number;
    }
    export type InputState = "queued" | "applied" | "failed" | "unknown";
    export type MouseButton = "left" | "right" | "middle";

    /** 坐标统一为 1280×720 参考系；宿主按窗口缩放。 */
    export interface ScriptPos {
        readonly script: string;
        readonly pos?: number;
        readonly valid: boolean;
    }
    export interface FrameInfo {
        readonly index: number;
        readonly script: string;
        readonly top: boolean;
        readonly pos?: number;
        readonly hash?: number;
        readonly presented?: boolean;
    }

    /**
     * EngineRead：同步、无暂停、便宜（RunCtx 只有 global.get；RenderCtx 没有 read）。
     *
     * ★ `kind: "string"` **已实现**：池里的文本是 **CP932 码位**，返回**已解码的 UTF-8 字符串**
     *   （宿主 `cp932ToWide` → `utf16ToUtf8`）；字形由字体决定，⛔ 不是"显示用简体"
     *   （玩家看到的简体字形 = 用宿主主 face 画：插件侧 `draw.text(..., { font: "host" })` = Amayui CN）。
     * ★ 失败 ⇒ **TypeError**，消息里带 `code=<原因>`（如 `bad_record` = 记录头 / size / ptr 不合法、
     *   `id_out_of_range` = 池下标越界）；⛔ 不返回 `0` / 空串冒充成功。
     * ★ `id` = **池下标**（不是某类别的 id；类别 id 的换算见 `lib/gamedata.ts` 的 `KIND_INFO`）。
     */
    export interface ReadApi {
        readonly global: {
            get<K extends GlobalKind>(kind: K, id: number): GlobalValue<K>;
        };
    }

    /** Edit：立即同步；暂停/控制点也可；不排进 Input 队列。 */
    export interface EditApi {
        /**
         * 跨帧 script global 写。★ `kind: "string"` **已实现（POC）**：值是 **UTF-8 字符串**，
         * 宿主按 CP932 编码后写进引擎的 `std::string` 记录（容量够 = 原地覆盖；不够 = 用 guest 堆
         * 重新分配并释放旧块）。⛔ 不接受数字隐式转串。
         * 失败回执的 `code` ∈ `id_out_of_range` / `type_mismatch` / `encode_failed`（含"编不进 CP932"
         * 与"超过记录上限 1 MiB"）/ `bad_record`（目标记录自相矛盾）/ `out_of_memory`（堆分配失败）。
         */
        readonly global: {
            set<K extends GlobalKind>(kind: K, id: number, value: GlobalValue<K>): Receipt;
        };
        /**
         * 当前 tick 那一拍**当前帧**的 int local。★ **持久**：立即写进 guest、**不登记恢复**，
         * 下一拍（乃至以后）读到的仍是新值（与 `tick.patch` 的 one-shot 相反）。
         * 只作用于**产生这个 Tick 的那次入口**的那一帧（`stale_tick` 与窗口外 ⇒ 回执 `not_hit`）。
         * 失败回执：`bad_target`（下标 ≥ 本帧 int_count / 地址不可写）、`no_key`（本帧没有 ENC key）。
         */
        readonly local: {
            set(index: number, value: number): Receipt;
        };
    }

    /** Input：串行、下一读点/按预算；一读点最多一条 guest 写。 */
    export interface InputApi {
        click(x: number, y: number, button?: MouseButton): InputReceipt;
        move(x: number, y: number): InputReceipt;
        down(button: MouseButton): InputReceipt;
        up(button: MouseButton): InputReceipt;
        status(id: number): InputState;
    }

    /** `ctx.at` / `ctx.once` / `ctx.waitAny` 的 where（五种形态）。 */
    export type AtWhere =
        | { readonly script: string; readonly pos: number }
        | { readonly script: string; readonly lo: number; readonly hi: number }
        | { readonly script: string }
        | { readonly opcode: number }
        | { readonly script: string; readonly opcode: number };

    /** `ctx.once` 的选项：`timeoutMs` 必填且 > 0（到期 = 失败截止，reject + fail Run）。 */
    export interface OnceOptions {
        readonly timeoutMs: number;
    }
    /** `ctx.waitAny` 的选项：`timeoutMs` 必填且 > 0。 */
    export interface WaitAnyOptions {
        readonly timeoutMs: number;
    }
    export interface WaitAnyResult {
        readonly index: number;
        readonly tick: Tick;
    }

    /** `Tick.now` = 本拍快照；读不到 opcode ⇒ 缺键。 */
    export interface TickNow {
        readonly script: string;
        readonly pos: number;
        readonly opcode?: number;
    }
    /** `Tick.local`：活读 guest local；越界 / 指针 0 / 没有 key ⇒ undefined。
     *  ★ 读 API 的 `ptrDword` 是 **DEC 语义值**（= 写目标 `localPtrInt` 的同一语义）；读 API 的命名是
     *    另一件事（本轮只改 patch 目标的名字）。 */
    export interface TickLocal {
        int(index: number): number | undefined;
        ptr(index: number): number | undefined;
        ptrDword(index: number): number | undefined;
    }
    /**
     * `tick.patch` 的目标（三选一）。
     * ★ `localPtrInt` 里的 `n` = **指针 local 的下标**（如 `local-ptr 2`），patch 的是**它指向的那个
     *   dword**（按 **int** 语义：写时 ENC、读回 DEC），⛔ 不是指针槽本身；`localInt` / `globalInt`
     *   才是 patch 槽本身。
     */
    export type InstrHookTarget =
        | { readonly localInt: number }
        | { readonly localPtrInt: number }
        | { readonly globalInt: number };
    /**
     * `tick.scriptlet(ops)` 的一条操作（**白名单只有四种**；⛔ `exit` / `exit-script` / `abort`
     * 在 API 上不可表达）。字段集是**严格**的：多一个字段 ⇒ TypeError。
     *   · `{op:"movGlobal", id, value}` = `mov (global-int id) value`（20 B；operand 1 type = 3）
     *   · `{op:"movLocal",  id, value}` = `mov (local-int id) value`（20 B；operand 1 type = 9，
     *     `id` = **当前帧的 int local 槽号**，必须 `< 帧的 int_count`，否则回执 `bad_target`）
     *   · `{op:"callScript", id}`          = `call-script id`（12 B）
     *   · `{op:"callGuest", pos}`          = `call pos`（12 B；`pos` 与 `ctx.at` 同坐标，目标必须
     *     在当前脚本体 `[body, body+16 MiB)` 内且不落在 scriptlet arena）
     */
    export type ScriptletOp =
        | { readonly op: "movGlobal"; readonly id: number; readonly value: number }
        | { readonly op: "movLocal"; readonly id: number; readonly value: number }
        | { readonly op: "callScript"; readonly id: number }
        | { readonly op: "callGuest"; readonly pos: number };
    /** `tick.scriptletImage(bytes, opts?)` 的 `opts`：镜像内 4 字节对齐的裸 u32 回填。 */
    export interface ScriptletImageOptions {
        /** bytes 内字节偏移（4 对齐）；不给 ⇒ 不写参数。 */
        readonly paramOffset?: number;
        /** 裸 u32（⛔ 不 ENC）；典型用途 = `mov (global-int b222) <mapId>` 的立即数。 */
        readonly paramValue?: number;
    }
    /** 指令点回调 / `once` resolve 的 Tick。 */
    export interface Tick {
        /** 链里第一条订阅的句柄（要自己的 id 就在 `at` 时存返回值）。 */
        readonly id: number;
        readonly now: TickNow;
        readonly local: TickLocal;
        readonly edit: EditApi;
        readonly input: InputApi;
        /** 本拍 one-shot 覆盖（下一拍按 CAS 恢复；`once` 的 Tick 回 `once_tick`）。 */
        patch(target: InstrHookTarget, value: number): Receipt;
        /**
         * ★ scriptlet（POC）：入口 = 本拍的 **`0x8C jmp`**（操作数 type 必须 0）。宿主把
         * `ops` 编码 + 尾条 `jmp <原 raw>` 写到 guest 的 scratch 页，把这条 jmp 的 raw 改成
         * "跳到该页"；payload 执行完由尾条 jmp 回到原目标。⛔ 不改 BIN、不复制 dispatcher。
         *
         * 结构错（不是数组 / 未知 op / 未知字段 / 非 0..2^32-1 整数 / 超过 16 条）⇒ **TypeError**
         * （不产生回执）。宿主侧失败 ⇒ 回执 `{accepted:false,applied:false,code}`：
         *   `bad_entry`（本拍不是 0x8C / type≠0）、`no_slot`（8 层全占）、`bad_op` /
         *   `too_many_ops`、`bad_target`（`callGuest` 的 `pos` 越界 / 落在 arena；
         *   `movLocal` 的 `id ≥ 当前帧 int_count`）；`ctx.once` 的 Tick ⇒ `once_tick`。
         * `applied=true` 仅当 payload 写完**且**入口覆盖被接受。
         * 只在 `ctx.at` 的 Tick 上可用；scriptlet 内部派发对外不可见（不派发给任何插件）。
         */
        scriptlet(ops: readonly ScriptletOp[]): Receipt;
        /**
         * ★ **构建期预编译镜像**：`bytes` = 已编码字节（4 的倍数，≤ 500；不含尾条 jmp）。
         * 宿主拷进 scratch 页、可选回填 `paramOffset/paramValue`（裸 u32），并追加
         * `jmp <入口原 raw>`；入口仍是本拍的 `0x8C jmp`。⛔ 不做运行时 ops 编码。
         */
        scriptletImage(bytes: readonly number[], opts?: ScriptletImageOptions): Receipt;
    }

    /** 一个注册项某一类入口（start / tick / render）的累计读数。单位 = **纳秒**（宿主墙钟 `pluginNowNs()`）。 */
    export interface ProfileCounters {
        /** 已**结算**的调用次数（不含正在执行的那一次；见 `ProfileApi.plugins` 的注）。 */
        readonly calls: number;
        /** `calls` 次的和。 */
        readonly totalNs: number;
        /** 单次最大值。 */
        readonly maxNs: number;
        /** 最近一次结算的耗时（`resetPlugins()` 之后回 0）。 */
        readonly lastNs: number;
    }

    /**
     * 一个注册项 = 一次 `registerPlugin({...})`。
     * ★ 顺序 = 注册顺序 = `ctx.facets()` / readout 的顺序（内置 `settings` 在最前）。
     * ★ **同名注册项是合法的**（`jsGlobalRegisterPlugin` 不去重）⇒ 唯一定位键是 `index`。
     */
    export interface ProfilePlugin {
        /** 注册序（0 起）。同名注册项靠它区分。 */
        readonly index: number;
        readonly name: string;
        /** 内置 `settings` module 的注册项（readout 照打；它不是用户插件）。 */
        readonly builtin: boolean;
        readonly start: ProfileCounters;
        readonly tick: ProfileCounters;
        readonly render: ProfileCounters;
    }

    /**
     * `ctx.profile`：宿主 profile 桥（**只 RunCtx**；`RenderCtx` 没有 `profile`）。
     *
     * ★ per-plugin 计时 = **归因，不是预算**：它与 `--profile`（AOT 派发采样）、`ctx.profile.begin/end`
     *   （窗口级 guest profile）、`CallbackDiag`（单次回调诊断）都**不是同一份读数**。
     * ★ 口径 = **墙钟**（`pluginNowNs()`）⇒ 被 OS 抢占 / 杀软 / 网络盘都会抬高读数。⛔ 不要拿它当
     *   2 ms 预算的判据（预算用 CPU 钟）。
     * ★ 三个桶**不能相加**当"总耗时"：一次入口里可以嵌套再进一个入口（内层也记），而且 tick 的
     *   共享 drain **不归因**（只用 `once` 不用 `at` 的插件 tick 桶会一直是 0）。
     * ★ 只归因 `start` / tick handler / `render` 三类入口；泵 / task continuation / `settleTasks` /
     *   宿主替用户付的组 ctx 成本**都不归因**。
     */
    export interface ProfileApi {
        /**
         * per-plugin 计时是否打开（CLI `--plugin-profile`；缺省 **false**）。
         * ★ 唯一的分支面。`false` ⇒ `plugins()` / `resetPlugins()` 一律 **TypeError**
         *   （⛔ 不返回 `[]`、⛔ 不返回一片 0 —— 那会被读成"所有插件都不耗时"，把一次忘记加 flag 的
         *   测量变成假结论）。
         */
        readonly available: boolean;
        begin(label: string): void;
        end(): void;
        /**
         * 每个注册项的三类入口读数（顺序 = 注册顺序 = `facets()`）。要求 `available === true` 且
         * 当前在 Run 侧入口（否则 TypeError）。
         * ★ 计数 = 已结算的样本；**当前正在执行的那一次不在里面**（它在窗口关闭时才入账）。
         * ★ 每次调用**新建**数组 / 对象（耗时随注册项数线性）⇒ **不要每帧调**。
         * ★ `number` 是双精度：`2^53 ns ≈ 104 天`，超出后不精确（只影响病程极长的 run）。
         */
        plugins(): readonly ProfilePlugin[];
        /**
         * 清零所有读数（连 readout 用的那份一起清 —— 只有一份账）。
         * 只允许在 Run 侧入口里调；`available=false` ⇒ TypeError（⛔ 不静默 no-op）。
         * ★ 若清零发生在某次入口执行**期间**，那一次入口的样本**被丢弃**（它们跨了清零点，归属
         *   无法判定）；清零之后开始的那次入口照常记账。
         * ★ readout 与它是同一份账 ⇒ reset 之后 run 收口的 `plugin-profile:` 行也归零。
         */
        resetPlugins(): void;
    }

    export interface AppDataStat {
        readonly exists: boolean;
        readonly isFile: boolean;
        readonly isDir: boolean;
        readonly size: number;
        readonly error?: string;
    }
    export interface AppDataApi {
        readonly available: boolean;
        readonly path: string | null;
        stat(rel: string): AppDataStat;
    }

    export interface ConfigReceipt {
        readonly applied: boolean;
        readonly code?: string;
    }
    /**
     * 一个配置域（`<--appdata>/plugin-config.json` 的 `domains.<id>`；`--plugin-param` 同域覆盖）。
     *
     * ★ 域 id / key 的 owner 是插件自己（README §配置域 有总表）。`adv`（`adv-jp-hover.ts`）当前收：
     * · 颜色 / 字号：`bg` / `fg` / `rubyFg` / `size` / `rubySize`；
     * · 排版 / 命中：`hover`（`0`/`1`）、`rect`（`{x,y,w,h}` 显式覆盖）、`wrapMargin`（折行右界收缩）；
     * · 背景：`bgPad`（左右 / 底部余量 0..24，缺省 8；⛔ 不用于顶部）、
     *   **`bgInsetLeft`**（背景左沿**右移** 0..24，缺省 **15**；`0` = 贴回层左沿 ——
     *   缺省值让 ADV 窗口自己的左边框露出来，同时仍盖住中文最左墨迹 214）、
     *   **`bgWidth`**（`"area"` 缺省 = 水平盖**引擎文本区**；`"bbox"` = 旧行为：只包日文墨迹）、
     *   **`bgLines`**（背景高度**固定**几行，1..3，缺省 **3**；1/2 行的页也按它画；
     *   顶边 = 第一行**行顶**（含 ruby 预留空间，有没有 ruby 都是同一条线）、底界 = 层 `textBottom`）、
     *   **`pua`**（`"dash"` 缺省 = `U+E000`–`U+E003` 每个画 `―` / `"strip"` = 旧行为：滤掉）。
     * 非法值一律 warn 一次 + 用缺省（⛔ 不静默 clamp）。
     */
    export interface ConfigDomain {
        get(key: string, fallback?: unknown): unknown;
        has(key: string): boolean;
        set(key: string, value: unknown): ConfigReceipt;
        delete(key: string): boolean;
        all(): Record<string, unknown>;
    }
    export interface ConfigApi {
        readonly available: boolean;
        domain(id: string): ConfigDomain;
    }

    /**
     * `ctx.patch` 的一页（索引 schema v3 的 `pages[]`）。
     *
     * `tokens` 是**按基线页内行序**的有序片段：`text` = `show-text` 字面量；`ruby` = `display-furigana`
     * 的 `word`（主词）/ `reading`（よみ）；`line` = `end-text-line`（**行封口**，没有其它字段）。
     * ★ 渲染日文请**照序追加 tokens，遇 `line` 换行**（⛔ 不要再按宽度把整串重排）；`japanese` /
     * `furigana` 是**兼容 / deprecated** 投影（`japanese.join("")` 会丢掉振り仮名主词）。
     * `font` 是 v3 的字体元数据（该页第一个文本指令那一刻；见 `PatchFont`）。
     */
    export type PatchToken =
        | { readonly kind: "text"; readonly text: string }
        | { readonly kind: "ruby"; readonly word: string; readonly reading: string }
        | { readonly kind: "line" };
    /**
     * 字体对象的一个颜色设置（索引 `font.mainColor` / `subColor`；v3）。
     *
     * ★ **构建期不折算 RGB**：`0x76` / `0x77` 的操作数可能是字面量（`literal`，`value` = 原值
     * 0..0xFFFFFF）或 `(global-int X)`（`global`，运行期 `ctx.read.global.get("int", globalInt)` 读 raw）。
     * 字节序口径：脚本侧是 `0xRRGGBB`；**运行期拿到的 raw 直接就是 `#RRGGBB`**（`bswap24` 是
     * 脚本侧 → 字体对象存储侧的变换，见索引 `describe()` 的「颜色字节序」）。
     */
    export type PatchColor =
        | { readonly kind: "literal"; readonly value: number }
        | { readonly kind: "global"; readonly globalInt: number };
    /** 一页 / 一支脚本的字体元数据（索引 schema v3；缺省值 = 引擎建字体对象时的 24 / 8 / 白 / 黑）。 */
    export interface PatchFont {
        /** A 支字号（`0x75` 的操作数；主文本用）。 */
        readonly fontSize: number;
        /** B 支字号（`0x197` 的操作数；振り仮名用）。 */
        readonly rubySize: number;
        /** 主色（`0x76` 的操作数；raw / global 引用）。 */
        readonly mainColor: PatchColor;
        /** 副色（`0x77` 的操作数；raw / global 引用）。 */
        readonly subColor: PatchColor;
    }
    export interface PatchGroup {
        /** group id（= `pages` 下标；**不是**物理页号 —— 空页不建 group）。 */
        readonly id: number;
        /** **兼容 / deprecated**：`tokens` 里 `kind:"text"` 的序列（只有 show-text 字面量）。 */
        readonly japanese: readonly string[];
        /** **兼容 / deprecated**：`tokens` 里 `kind:"ruby"` 的序列（`[主词, よみ]`）。 */
        readonly furigana: readonly (readonly [string, string])[];
        /** ★ **按基线页内行序**的日文片段（schema v3；空页 = `[]`）。 */
        readonly tokens: readonly PatchToken[];
        /** 该页的字体元数据（字号 / 振り仮名字号 / 主色 / 副色；v3）。 */
        readonly font: PatchFont;
        /** 该页 `show-text` / `display-furigana` / `end-text-line` 的 pos（与 `Tick.now.pos` 同坐标系）。 */
        readonly sites: readonly number[];
    }
    /** `ctx.patch.lookup` 的命中；`page` 与 `groupId` 同值（索引没有物理页号）。 */
    export interface PatchLookup {
        readonly groupId: number;
        readonly page: number;
    }
    /**
     * ADV 文本层的一层几何（`ctx.patch.layout()` 的 `layers[]`）。
     *
     * 来源是构建期索引（`SYSTEM4.BIN` 的 `0x70` 层矩形 / `0x79` 文本原点 / `0x303` 对齐对 /
     * `0x1c1` 文本区宽高拷贝），⛔ 不是插件里的"按脚本名硬编码"表。
     */
    export interface PatchAdvLayer {
        readonly layer: number;
        readonly x: number;
        readonly y: number;
        readonly w: number;
        readonly h: number;
        readonly originX: number;
        readonly originY: number;
        /** `0` = 不对齐（按文本原点）；`1` = 居中；`2` = 靠另一端。 */
        readonly alignMode: number;
        /** 对齐基准（层内、未缩放；与 `x`/`y` 同一坐标空间）。 */
        readonly alignBase: number;
        /**
         * 文本区**右界**（`0x1c1` 的宽拷贝；层内坐标、未缩放）。**可选**：该层没被 `0x1c1` 写过
         * ⇒ 属性不存在（如层 8）⇒ 消费方退回 `w`。★ 折行的阈值是它（相对文本原点），不是层宽 `w`。
         */
        readonly textRight?: number;
        /** 文本区**高**（`0x1c1` 的高拷贝）；**可选**，同 `textRight`。 */
        readonly textBottom?: number;
    }
    /**
     * 默认层规则：`CALLBACK_LOAD.BIN` 的 `i080` 两支。
     * 运行期读 `ctx.read.global.get("int", rule.globalInt)`；等于 `equals` ⇒ `whenTrue`，否则 `whenFalse`。
     */
    export interface PatchLayerRule {
        readonly globalInt: number;
        readonly equals: number;
        readonly whenTrue: number;
        readonly whenFalse: number;
    }
    /** `ctx.patch.layout()`：ADV 文本层几何 + 默认层规则（索引 manifest 的可选 `advLayout`）。 */
    export interface PatchAdvLayout {
        readonly rule?: PatchLayerRule;
        readonly layers: readonly PatchAdvLayer[];
    }
    /**
     * ADV 日文反查（**只 RunCtx**；索引 = 宿主 `--overlay-index <dir>` 给的生成物目录）。
     *
     * - 没接索引 / 索引坏 ⇒ `available === false`（`reason` 有原因时是 string），
     *   `lookup` / `group` 返回 `undefined` —— ⛔ 不崩、⛔ 不编造 group。
     * - `available === true` 时 `reason` 仍可能出现（manifest 里有页数不等的脚本 ⇒ 那些脚本没索引）。
     * - 参数类型错 ⇒ **TypeError**（`script` 必须是非空 string；`pos` / `id` 是 uint32）。
     * - `lookup` 没命中（pos 不在索引里 / 脚本不在 manifest）⇒ `undefined`。
     */
    export interface PatchApi {
        readonly available: boolean;
        readonly reason?: string;
        lookup(script: string, pos: number): PatchLookup | undefined;
        group(script: string, id: number): PatchGroup | undefined;
        /**
         * ADV 文本层几何 + 默认层规则（manifest 的可选 `advLayout`；没有 ⇒ `undefined`）。
         * ★ 用它**自动定位** ADV 窗口（层矩形 + 原点 + 对齐）；`adv.rect` 只作显式覆盖 / 兜底。
         */
        layout(): PatchAdvLayout | undefined;
    }

    /** `ctx.mountScriptBins` 的一个条目：`name` 进文件表（宿主加 `$6$` 前缀），`bytes` = 合法 v4 BIN。 */
    export interface ScriptBin {
        readonly name: string;
        readonly bytes: readonly number[];
    }
    /** `ctx.mountScriptBins` 的后端：`auto` = 有 `--appdata` 走 shadow，否则 virtual。 */
    export interface MountScriptBinsOptions {
        readonly backend?: "auto" | "virtual" | "shadow";
    }
    /**
     * `ctx.mountScriptFiles` 的一个条目：**宿主读文件**，插件只交名字 + 相对路径。
     *
     * `name` 进 zone-6 文件表（宿主加 `$6$` 前缀；可打印 ASCII、< 60 B）；
     * `path` 是**分发文件**的相对路径，宿主按序解析：① `<distRoot>/plugin-bins/`（开发树）
     * ② `<插件模块目录>/bins/`（发行树）。⛔ 插件不传 BIN 字节（那会变成运行期构造）。
     */
    export interface ScriptFile {
        readonly name: string;
        readonly path: string;
    }
    /** `ctx.mountScriptFiles` 的后端（语义同 `MountScriptBinsOptions`）。 */
    export type MountScriptFilesOptions = MountScriptBinsOptions;

    /** RunCtx：`start(ctx)` 的参数，也是 `ctx.task(async (t) => …)` 的 continuation 参数。 */
    export interface RunCtx {
        readonly read: ReadApi;
        /**
         * **扁平测试视图**：只来自 `--plugin-param <json>` 的覆盖（key = 域内 key，值统一 string；
         * 同名 key 后写覆盖）。只给测试 / 夹具用；主业务配置走 `ctx.config`。
         */
        readonly params: Readonly<Record<string, string>>;
        readonly appdata: AppDataApi;
        readonly config: ConfigApi;
        /**
         * 注册若干脚本 BIN（**只允许在 `start(ctx)` 里调**；宿主会在引擎 boot / `*.AAI` 枚举之前
         * 合成 zone-6 的 `APPEND06.AAI` + `.ALF` 并挂到 guest 根）。
         *
         * 返回统一文件 id（`0x06000000 + i`），`call-script <id>` 装载第 i 个 BIN。
         * 两个后端（`opts.backend`）：`shadow` 写 `<appdata>/Game/`；`virtual` 挂进 VFS 内存。
         * 失败 ⇒ **TypeError**（消息带原因），⛔ 不返回空数组。
         */
        mountScriptBins(bins: readonly ScriptBin[], opts?: MountScriptBinsOptions): readonly number[];
        /**
         * ★ **挂载分发文件里的脚本 BIN**（产品路径；`mountScriptBins` 只作为"传字节"的旧口保留）。
         *
         * 宿主按 `files[i].path` **自己读文件**（上限 **64 KiB**），检查头是 v4 `SYS4450 `，再走与
         * `mountScriptBins` **同一条**合成 / 挂载链（zone-6 `APPEND06.AAI` + `.ALF`）。
         *
         * 解析顺序（`path` 相对"插件资源根"）：① `<distRoot>/plugin-bins/`（开发树）
         * ② `<插件模块目录>/bins/`（发行树，即 `resources/plugins/bins/`）。
         *
         * 返回统一文件 id（`0x06000000 + i`），与 `mountScriptBins` 的 id 空间**同一个累积表**
         * （⇒ `ctx.updateScriptBin` 对两种挂载发的 id 都成立）。只允许在 `start(ctx)` 里调。
         * 失败（文件缺失 / 超上限 / 头不对 / 名字不合法）⇒ **TypeError**（消息带原因；⛔ 不返回空数组）。
         */
        mountScriptFiles(
            files: readonly ScriptFile[],
            opts?: MountScriptFilesOptions,
        ): readonly number[];
        /**
         * ★ **运行期等长替换**某个已挂脚本 BIN 的字节（`id` = `mountScriptBins` 返回过的那个）。
         *
         * 为什么存在：引擎只在 boot 枚举一次 `*.AAI`（TOC 的 `offset/len` 被抄进引擎的文件表），
         * 但 `call-script` **每次执行都重新打开 ALF 读字节** ⇒ 只要**长度不变**，换内容对引擎透明。
         * 长度变 ⇒ 后面条目的偏移全错（宿主拒绝，抛 TypeError —— ⛔ 不静默改偏移）。
         *
         * 允许的入口 = Run 侧（`ctx.at` handler / `task` / Run 回调），render 里 TypeError。
         * 典型用法：开一个固定长度（尾部补 0）的 BIN 槽，数据/坐标变化时重建字节再换进去。
         */
        updateScriptBin(id: number, bytes: readonly number[]): void;
        /**
         * UTF-8 → **CP932 字节**（`number[]`，每个元素 0..255）。码表在宿主（`core/cp932.*`），
         * ⛔ 插件侧不维护第二张表；不可编码的码位按 Windows 语义落成 `'?'`。
         * 给 `lib/bin-builder.ts` 的 type 2 内联串参数用。
         */
        encodeCp932(text: string): readonly number[];
        /**
         * profile 桥（窗口级 `begin/end` + per-plugin 读数）。
         * ★ `available` 是 per-plugin 计时的开关快照（CLI `--plugin-profile`）⇒ **先看它**再调
         *   `plugins()` / `resetPlugins()`（关着时那两个抛 TypeError）。
         */
        readonly profile: ProfileApi;
        /** ADV 日文反查（**只 RunCtx**；缺索引 `available=false`，不崩）。 */
        readonly patch: PatchApi;
        /** 一条同步订阅（同点多条 = 一条链：`next()` 继续、不调 = 截断）。 */
        at(where: AtWhere, handler: (tick: Tick, next: () => void) => void): number;
        /** 撤一条订阅（幂等：不存在 ⇒ false）。 */
        off(id: number): boolean;
        /** 单点等待；命中 resolve `Tick`，`timeoutMs` 到期 reject + fail Run。 */
        once(where: AtWhere, options: OnceOptions): Promise<Tick>;
        /** 多臂等待：第一条命中胜出，其余臂立刻撤掉。 */
        waitAny(arms: readonly AtWhere[], options: WaitAnyOptions): Promise<WaitAnyResult>;
        /** 墙钟延迟（不是 trigger；由泵推进；不 fail Run）。 */
        delay(ms: number): Promise<void>;
        /** 登记一个协程（必须返回 Promise）；settle 之后 Run 才可能收口。 */
        task(fn: (ctx: RunCtx) => Promise<unknown>): void;
        fail(name: string, reason: string): void;
        /** 结束本 Run；只记 exit code，**不**改宿主进程的退出码（R3）。 */
        finish(exitCode: number, reason?: string): void;
        /** 请求宿主停机（停因 `stopped`，归因 `plugin: quit`）；没有 verdict ⇒ 宿主 exit 0。 */
        quit(reason?: string): void;
        /**
         * 结束本 Run **并**请求宿主在下一个块边界停机（停因 `plugin-exit`）。
         *
         * · `code = 0` ⇒ 正常结局（宿主 exit 0）；`code != 0` ⇒ 非正常结局（宿主 exit 2）。
         * · `code` 必须是 `0..255` 的整数，否则 TypeError；`reason` 进停因 detail 与一行 stderr。
         * · 不改 guest 状态（寄存器 / 内存 / shim 返回值都不动）；块内 guest `ExitProcess`
         *   与 `--max-frames` 仍会先 break。
         */
        exit(code: number, reason?: string): void;
    }

    export interface DrawStyle {
        readonly fill?: string;
        readonly color?: string;
        readonly size?: number;
        readonly bold?: boolean;
        readonly key?: string;
        readonly z?: number;
        /**
         * 主 face 选择（只对 `text` / `measure` 有意义）：
         * · 缺省 / `"std"` = 标准字体（宿主 `--std-font <绝对路径>` / 缺省查找；
         *   UI / 插件绘制的缺省值）；
         * · `"host"` = 宿主主 face（Amayui CN；与 GDI / 游戏文本同一份）；
         * · `"jp"` = `"std"` 的旧名别名（保留兼容；与 `"std"` 完全等价）。
         *   ⛔ 宿主没配标准 face / 文件坏了 ⇒ 宿主侧退回 host（同字宽、不崩），**不抛错**。
         * ⛔ 未知值 / 非字符串 ⇒ TypeError；在 `rect` 上传它 ⇒ TypeError（没有文本可画）。
         * ★ 宿主**不向插件暴露**"标准 face 到底装上没有"（没有 `available`）：选 `"std"` 就是
         *   请求这个通道，缺席由宿主退回 host —— 同一份插件在两种环境都能跑。
         */
        readonly font?: "std" | "host" | "jp";
        /** 以下字段运行期**不支持**（TypeError）；留在类型里只为示例展示"不支持"的写法。 */
        readonly stroke?: string;
        readonly width?: number;
        readonly alpha?: number;
        readonly align?: string;
    }
    export interface TextStyle extends DrawStyle {}
    export interface DrawApi {
        rect(x: number, y: number, w: number, h: number, style?: DrawStyle): void;
        text(x: number, y: number, text: string, style?: TextStyle): void;
        measure(text: string, style?: TextStyle): { readonly width: number; readonly height: number };
    }

    export type UiState = unknown;
    export interface UiApi {
        show(id: string, state?: UiState): void;
        hide(id: string): void;
        set(id: string, state: UiState): void;
        visible(id: string): boolean;
        get(id: string): UiState | undefined;
        readonly state: UiState;
    }

    /** 渲染元素的视觉类别（与脚本来源 opcode 正交）。 */
    export type RenderKind = "sprite" | "mesh" | "text" | "fill" | "movie" | "unknown";
    /** 影子表的类别（Phase 1 只有 `draw-item`）。 */
    export type RenderTable = "draw-item" | "mesh" | "text" | "host";
    /** 元素与最终 draw 事实的关联状态。 */
    export type RenderJoin = "none" | "exact" | "ordered" | "ambiguous" | "stale";

    export interface RenderRect {
        readonly x: number;
        readonly y: number;
        readonly w: number;
        readonly h: number;
    }

    /** 一个分块（普通纹理 1 条；`DividedTexture` 1..N 条）。 */
    export interface RenderPart {
        readonly screen: RenderRect;
        readonly srcX: number;
        readonly srcY: number;
        readonly srcW: number;
        readonly srcH: number;
    }

    /** 本 Present 的最终 draw 结果（join 成功才有）。 */
    export interface RenderPresent {
        /** 合并后的最终屏幕矩形（与 `ctx.draw` 同一 1280×720 参考系）。 */
        readonly screen: RenderRect;
        readonly srcX: number;
        readonly srcY: number;
        readonly srcW: number;
        readonly srcH: number;
        /** = 最终 src 左上 − 元素 src 左上；动画帧偏移（精确，不是近似）。 */
        readonly srcDeltaX: number;
        readonly srcDeltaY: number;
        /** 真的提交了 **且** 与后缓冲相交。 */
        readonly visible: boolean;
        /** 本 Present 内的提交序（0 = 先）。 */
        readonly drawOrder: number;
        /** 同一元素本帧被画了几次（多趟 DRAWOBJ / 重复提交）。 */
        readonly occurrences: number;
        readonly parts: readonly RenderPart[];
    }

    /**
     * 一个**脚本期渲染元素**（影子表的一行；Phase 1 = `0x1fb` 的绘制项）。
     *
     * ★ `key` 是绘制键（稳定身份）；`script` / `pos` 是**最后写入者**（与引擎一致：同一 key 后写覆盖）。
     * ★ `present` 只有本 Present 真的画了才有；没有 fact 的元素也在 `elements` 里（`present` 缺键）。
     * ★ `textureId` = 运行期纹理槽；`source` = 该槽绑定的 ALF / 文件来源（`0x1f8` 空白创建没有来源）。
     */
    export interface RenderElement {
        readonly key: number;
        readonly table: RenderTable;
        readonly epoch: number;
        readonly kind: RenderKind;
        readonly opcode: number;
        readonly script: string;
        readonly pos: number;
        readonly textureId?: number;
        readonly textureGen?: number;
        readonly source?: { readonly kind: "alf" | "file" | "unknown"; readonly id: number };
        /** 脚本给的 base 源矩形（动画帧偏移**不**在这里，见 `present.srcDeltaX/Y`）。 */
        readonly src?: RenderRect;
        /** 脚本给的 base 位置（诊断）。 */
        readonly dst?: { readonly x: number; readonly y: number };
        readonly width?: number;
        readonly height?: number;
        readonly color?: number;
        readonly tag?: string;
        readonly present?: RenderPresent;
        /** 最后一次 join 上的 Present frame。 */
        readonly seenFrame: number;
        readonly join: RenderJoin;
    }

    /** 宿主观察到的**原始** draw 事实（`game.draws().facts`）。 */
    export interface RenderFact {
        readonly kind: RenderKind;
        /** 纹理身份（`TextureInfo::serial`；0 = 无纹理）。 */
        readonly texture: number;
        readonly textureId?: number;
        readonly elementKey?: number;
        readonly x: number;
        readonly y: number;
        readonly w: number;
        readonly h: number;
        readonly srcX: number;
        readonly srcY: number;
        readonly srcW: number;
        readonly srcH: number;
        readonly visible: boolean;
        readonly drawOrder: number;
        readonly color: number;
        readonly textureWidth: number;
        readonly textureHeight: number;
    }

    /** 内容事件（Phase 2；当前恒为空数组 / 缺键）。 */
    export interface RenderContent {
        readonly kind:
            | "texture-text"
            | "texture-fill"
            | "clear"
            | "frame-step"
            | "set-target"
            | "texture-bind"
            | "texture-release";
        readonly textureId?: number;
        readonly source?: { readonly kind: "alf" | "file" | "unknown"; readonly id: number };
        readonly rect?: RenderRect;
        readonly color?: number;
        readonly text?: string;
        readonly script: string;
        readonly pos: number;
        readonly frame: number;
    }

    /** `game.render(query?)` 的过滤条件（过滤在 C++ 做，减少每帧 JS 对象数）。 */
    export interface RenderQuery {
        kind?: RenderKind | readonly RenderKind[];
        script?: string;
        pos?: number;
        key?: number;
        tag?: string;
        visible?: boolean;
        presented?: boolean;
        includeContent?: boolean;
        includeUnmatched?: boolean;
        /** 把原始 facts 一并带上（诊断；`game.draws()` 是它的专用入口）。 */
        includeFacts?: boolean;
        limit?: number;
    }

    /**
     * 本帧渲染元素快照。`undefined` = 没有源（headless / 叠层没开）⇒ ⛔ 不要编空数组。
     * ★ `stale=true` = 本 Present 没有新 facts（暂停 / 重绘）；`elements[].present` 保留上一次 join 的结果。
     * ★ `epoch` = 场景代号（`0x1f6` / `0x23d` 时变）⇒ 变了就清插件自己的 `key` 缓存。
     */
    export interface RenderSnapshot {
        readonly ok: boolean;
        /** == `game.frame`（同一 Present）。 */
        readonly frame: number;
        /** 每个 Present +1。 */
        readonly generation: number;
        /** 本 Present 有新 facts 才 +1。 */
        readonly drawSerial: number;
        readonly stale: boolean;
        readonly epoch: number;
        readonly script?: string;
        readonly geometry: {
            readonly sourceW: number;
            readonly sourceH: number;
            readonly refW: number;
            readonly refH: number;
        };
        readonly elements: readonly RenderElement[];
        readonly facts?: readonly RenderFact[];
        readonly content?: readonly RenderContent[];
        readonly unmatched?: number;
    }

    /** RenderCtx.game：本帧读数（无源 ⇒ undefined；⛔ 不编 0）。 */
    export interface GameRead {
        readonly frame: number;
        readonly fps?: number;
        readonly script?: string;
        readonly worst?: { readonly frames: readonly FrameInfo[]; readonly ms: number };
        readonly click?: { readonly x: number; readonly y: number; readonly button?: string };
        readonly hover?: { readonly x: number; readonly y: number };
        readonly active?: boolean;
        readonly overlayKeySeq?: number;
        mouse(): { readonly x: number; readonly y: number; readonly buttons: { readonly left: boolean; readonly right: boolean; readonly middle: boolean } } | undefined;
        localFrames(): readonly FrameInfo[] | undefined;
        /**
         * 本帧**渲染元素**（已 join）。没有源 ⇒ `undefined`。
         *
         * ★ 插件只按 `key / script / pos / kind` 过滤并画；⛔ 不读相机、⛔ 不算世界→屏幕变换。
         * ★ `type=5` 这类**游戏语义**不进快照：插件在 `ctx.at` 里读 `tick.local` 把 `key` 映射成语义。
         */
        render(query?: RenderQuery): RenderSnapshot | undefined;
        /** 本帧**原始 draw 事实**（诊断 / 不需要 key 的插件）。没有源 ⇒ `undefined`。 */
        draws(): {
            readonly ok: boolean;
            readonly frame: number;
            readonly generation: number;
            readonly drawSerial: number;
            readonly stale: boolean;
            readonly facts: readonly RenderFact[];
            readonly unmatched?: number;
        } | undefined;
    }

    /** RenderCtx：`render(rctx)` 的参数（**只有**这四个成员）。 */
    export interface RenderCtx {
        readonly draw: DrawApi;
        readonly ui: UiApi;
        readonly config: ConfigApi;
        readonly game: GameRead;
    }

    /** 一条设置项的 schema（设置页据此画控件；值类型只有 bool / number）。 */
    export interface SettingsEntrySpec {
        readonly type: "bool" | "number";
        readonly label: string;
        readonly default?: unknown;
        readonly min?: number;
        readonly max?: number;
        readonly step?: number;
    }

    /**
     * 插件自报的设置 schema（`registerPlugin({ settings })` 的入参）。
     *
     * 宿主在 **module 顶层求值期**收集并归一（⛔ 不调 `start`），装载后写进保留域
     * `settings.schema.<domain>`；坏声明只丢自己 + 一行 warning，不打死装载。
     */
    export interface SettingsSpec {
        readonly domain: string;
        readonly title: string;
        readonly owner?: string;
        readonly live: "frame" | "run" | "restart";
        readonly entries: Record<string, SettingsEntrySpec>;
    }

    export interface PluginModule {
        /** 宿主只知道这个名字（readout / 错误归属）。 */
        readonly name: string;
        start?(ctx: RunCtx): void;
        render?(ctx: RenderCtx): void;
        /** 设置 schema：**module 顶层**声明（装载期就能拿到，与 `start` 是否成功无关）。 */
        readonly settings?: SettingsSpec;
    }
}

// ---------------------------------------------------------------------------
// 独立全局 `registerPlugin`（**插件上下文**的全局；不是 `@amayui/lift-plugin` 的导出）
//
// ★ 每个 module **顶层**调用一次（依赖模块各自注册自己）；宿主按 module 求值顺序收集。
// ★ `start` 必须同步返回 `undefined`（Promise / 其它返回值 ⇒ 整体装载失败）。
// ---------------------------------------------------------------------------
declare function registerPlugin(plugin: import("@amayui/lift-plugin").PluginModule): void;

// ---------------------------------------------------------------------------
// 独立全局 `log`（**插件上下文**的全局；不是 `@amayui/lift-plugin` 的导出）
//
// ★ 与其余日志出口是同一份宿主实现（一行一条、有界、连续去重）；`data` 当前不进日志行。
// ★ 可用范围：start / task continuation / at handler / render / 泵。
// ★ `message` 非字符串 ⇒ 先 `String(message)`（所以 `log.info(42)` 打 `42`）。
// ★ 只装在**插件装载路径**（`--plugin` 的 ES module）。
// ---------------------------------------------------------------------------
interface LogGlobal {
    info(message: unknown, data?: unknown): void;
    warn(message: unknown, data?: unknown): void;
    error(message: unknown, data?: unknown): void;
    debug(message: unknown, data?: unknown): void;
}
declare const log: LogGlobal;
