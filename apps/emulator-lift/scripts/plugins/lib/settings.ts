// emulator-lift · 插件侧**唯一**的取配置入口（`lib/`；只被 `scripts/plugins/` 的入口 import）
//
// ★ 为什么有一层 lib（2026-11-25）：`load-save.ts` / `scenario-save10-field.ts` 各自抄了一份
//   `configDomainOrNull` + `hasConfig` + `intSetting` / `boolSetting` / …；`field-point-visible.ts`
//   也有一份。四份语义**不完全一样**（`precheck` 收 `"true"`、`on` 只收数字…），改一处另一处静默过期。
//   ⇒ 本文件是"`ctx.config`（含 `--plugin-param` 覆盖）> `ctx.params` 扁平视图 > 默认"这条
//   优先级的**唯一**实现。
//
// ★ v2（2026-11-28）：语义全留（`ctx.config` / `ctx.params` 是"保留"面，不是兼容层）；唯一改动是
//   日志从 `ctx.log` 换成**全局 `log`**（`log.warn`）。`ctx.config` 的门 = **Run 侧入口**
//   （Run 回调 / task continuation / 泵；P0 起 tick handler 里经存下来的 RunCtx 也可用）⇒
//   "每拍重读配置"在 tick handler 里是**允许**的（`field-point-visible` 的 live 语义靠这条）。
//
// 口径（父级裁决 `.tmp/settings-overlay/decision.md` D1/D3）：
//   · `openConfigDomain` 只在 `config.available === true` 时返回域对象；否则 **null**（完全回退 params）。
//     ★ 调用点用 `domain === null || !domain.has(k)` 收窄（⛔ 不要 `@ts-ignore`、⛔ 不要把类型改宽）。
//   · "给了"的判据 = **存了这个 key**（`slot:0` / `on:false` / `""` 之外的 falsy 值也算给了）。
//     实现在 `configValue()`：一次 `get(key, MISSING)`（⛔ 不是 has+get 两次）；哨兵对象是**同一个
//     JS 引用**（宿主 `get` 对 "没有这个 key" 走 `JS_DupValue(fallback)`）⇒ `raw === MISSING` 可靠。
//   · **`null` = 没给**（与 2026-11 前逐字一致）：`<domain>.<key>: null` ⇒ 回退 `ctx.params` / 默认，
//     ⛔ 不 throw（旧 API 就是这么读的；`null` 不是一种合法的设置值）。
//   · 非法值一律 **throw**（文案带 `<domain>.<key>`）；⛔ 不做范围钳制 / ⛔ 不偷偷换默认值。
//   · 设置 schema 的**写侧已不在本文件**（C1a，2026-12-03）：插件在 module 顶层
//     `registerPlugin({ settings })` 声明，宿主装载期归一后写进保留域 `settings.schema`。
//     本文件只保留读侧（`openConfigDomain` / `boolSetting` / `intSetting` / …）与域名字面量。
//
// ⛔ 本文件不 import `scripts/ui/` 的任何东西（两个 JS 上下文互不 import）；⛔ 不用 `JSON` / `Date` /
//   `RegExp`（沙箱没有）；⛔ 不写裸 `0x…` 字面量（`tools/test/script-map.test.mjs` 扫 `lib/`）。

import type { ConfigDomain, RunCtx, SettingsSpec } from "@amayui/lift-plugin";

/**
 * 设置注册表所在的**保留域**（D1）。
 * ★ 页面侧 `scripts/ui/settings-page.js` 里有同一个字面量 —— 跨上下文不能 import ⇒ 两处都别改名。
 */
export const SETTINGS_SCHEMA_DOMAIN: string = "settings.schema";

/** `get(key, MISSING)` 的哨兵：区分"没有这个 key"与"存了 `null` / `false` / `0` / `""`。 */
const MISSING: Readonly<{ missing: true }> = { missing: true };

/**
 * 配置文件可用才返回域对象（否则 **null** ⇒ 完全回退到 `ctx.params`）。
 *
 * @param ctx RunCtx。
 * @param domainId 配置域 id（`^[A-Za-z0-9._-]{1,64}$`）。
 */
export function openConfigDomain(ctx: RunCtx, domainId: string): ConfigDomain | null {
    const config = ctx.config;
    if (config === undefined || config === null || config.available !== true) return null;
    return config.domain(domainId);
}

/**
 * 读一个配置值；**没有这个 key / 值是 `null`** ⇒ `undefined`。一次宿主调用（`has` + `get` 是两次）。
 *
 * ★ `null` 也算"没给"（与 2026-11 前的逐字口径一致）：旧代码把 `<domain>.<key>: null` 当没写这个
 *   key ⇒ 回退 `ctx.params` / 默认。⛔ 不要把 `null` 当"值非法"扔给 `normalizeBool`（那会让旧配置
 *   在 `start` 里 throw、Run 直接 failed）。
 *
 * @param domain 域对象（不可用 = null）。
 * @param key 配置键。
 */
function configValue(domain: ConfigDomain | null, key: string): unknown {
    if (domain === null) return undefined;
    const raw = domain.get(key, MISSING);
    if (raw === MISSING || raw === null) return undefined;
    return raw;
}

/**
 * `--plugin-param` 覆盖的扁平视图（`ctx.params`）的空判（`undefined` / `null` / 空白串 = 没给）。
 *
 * @param params 插件参数表。
 * @param key 参数名。
 */
function paramOrUndefined(params: Readonly<Record<string, string>>, key: string): string | undefined {
    const raw = params[key];
    if (raw === undefined || raw === null || String(raw).trim() === "") return undefined;
    return String(raw);
}

/** 报错用的 `<domain>.<key>`（`domainId` 缺省 = 只有 key）。 */
function describe(domainId: string | undefined, key: string): string {
    return domainId === undefined || domainId === "" ? key : domainId + "." + key;
}

/** 范围文案（`Infinity` = 无上界）。 */
function rangeText(min: number, max: number): string {
    if (max === Infinity) return min <= 0 ? "非负" : ">=" + min;
    return "[" + min + "," + max + "]";
}


/**
 * 取一条设置项的**声明缺省**（`registerPlugin({ settings }).entries[key].default`）。
 *
 * ★ 为什么有这条（REQ-01M8S98VP1CK29T9GTG56X5EWY）：schema 的 `default`（宿主写进保留域
 *   `settings.schema`，设置页据此画初值 / 改不到时的基数）与代码读点的 fallback 必须是**同一份**。
 *   读点手写 `boolSetting(ctx, domain, "on", false)` 就是手抄了第二份，可以静默漂
 *   （页面显示 10、插件实际用 5）。⇒ 读点一律写成 `settingDefault(SPEC, key, 兜底)`。
 *
 * ★ **纯函数**：只读传入的声明对象，**永不抛错**，不碰 `ctx` / 宿主 / 日志（读点每次 fire 都会调）。
 *   两条硬化与设置页同侧（`scripts/ui/settings-page.js` 的 `entryDefaultBool` / `entryDefaultNumber`）：
 *   · `type === "bool"` 但 `default` 不是 boolean ⇒ 返回 `fallback`；
 *   · `type === "number"` 但 `default` 不是有限 number ⇒ 返回 `fallback`。
 *   其它形状（今天的类型只有 bool / number）原样交回 —— 调用点的 `T` 必须与 `entry.type` 对齐。
 *
 * @param spec 插件自报的 settings 声明（通常是模块级常量）。
 * @param key 设置项 key（`spec.entries` 的键）。
 * @param fallback 没登记 / 没给 `default` / 值类型不匹配时的兜底。
 */
export function settingDefault<T>(spec: SettingsSpec, key: string, fallback: T): T {
    // `noUncheckedIndexedAccess` 不在发行插件这档 ⇒ 显式标成可空，下面的 `undefined` 判据才有意义。
    const entry: SettingsSpec["entries"][string] | undefined = spec.entries[key];
    if (entry === undefined || entry.default === undefined) return fallback;
    const value = entry.default;
    if (entry.type === "bool" && typeof value !== "boolean") return fallback;
    if (entry.type === "number" && (typeof value !== "number" || !Number.isFinite(value))) {
        return fallback;
    }
    return value as T;
}

/** `intSetting` 的选项。 */
export interface IntSettingOptions {
    readonly min?: number;
    readonly max?: number;
    readonly domainId?: string;
    readonly coerce?: boolean;
}

/**
 * 整数设置：**config 优先**（存了就算给了），否则 `ctx.params`，再否则 `fallback`。
 *
 * ★ `opts.coerce === true` 时 config 侧也接受可转成数字的字符串（`load-save` 的 `timeoutMs` 旧行为
 *   就是 `Number(raw)`）；缺省 **strict**（config 值必须是 number 本身）。
 * ★ **不做范围钳制**：越界 = 非法 = throw（范围真源永远在调用方 / `lib/save.ts`）。
 */
export function intSetting<T>(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    key: string,
    fallback: T,
    opts?: IntSettingOptions,
): number | T {
    const min = opts !== undefined && opts.min !== undefined ? opts.min : 0;
    const max = opts !== undefined && opts.max !== undefined ? opts.max : Infinity;
    const label = describe(opts !== undefined ? opts.domainId : undefined, key);
    const raw = configValue(domain, key);
    if (raw !== undefined) {
        const value =
            opts !== undefined && opts.coerce === true && typeof raw !== "number" ? Number(raw) : raw;
        if (
            typeof value !== "number" ||
            !Number.isFinite(value) ||
            !Number.isInteger(value) ||
            value < min ||
            value > max
        ) {
            throw new Error(`config ${label} 需要 ${rangeText(min, max)} 的整数（收到 ${String(raw)}）`);
        }
        return value;
    }
    const text = paramOrUndefined(ctx.params, key);
    if (text === undefined) return fallback;
    const value = Number(text);
    if (!Number.isFinite(value) || !Number.isInteger(value) || value < min || value > max) {
        throw new Error(`${label} 需要 ${rangeText(min, max)} 的整数（收到 ${text}）`);
    }
    return value;
}

/** 只有 `domainId` 的选项（bool / text 设置）。 */
export interface DomainIdOptions {
    readonly domainId?: string;
}

/**
 * 布尔设置的**并集语义**（2026-11-25 统一）：`boolean` / 数字 `0|1` / 字符串
 * `"0" "1" "true" "false"`（大小写不敏感、两端空白忽略）。其它一律 throw。
 *
 * ★ 与 `precheck` 的旧口径对齐（它本来就收 `"true"`），并把 `field-point-visible` 的
 *   `on`/`diag` 一起收进来（旧实现收任意非零整数 —— 那一档**不放宽**到 `2`，见 README）。
 */
export function boolSetting<T>(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    key: string,
    fallback: T,
    opts?: DomainIdOptions,
): boolean | T {
    const label = describe(opts !== undefined ? opts.domainId : undefined, key);
    const raw = configValue(domain, key);
    if (raw !== undefined) return normalizeBool(raw, label);
    const text = paramOrUndefined(ctx.params, key);
    if (text === undefined) return fallback;
    return normalizeBool(text, label);
}

/**
 * @param raw 配置值 / params 字符串。
 * @param label 报错用的 `<domain>.<key>`。
 */
function normalizeBool(raw: unknown, label: string): boolean {
    if (typeof raw === "boolean") return raw;
    if (typeof raw === "number") {
        if (raw === 0) return false;
        if (raw === 1) return true;
        throw new Error(`config ${label} 需要 boolean 或 0/1（收到 ${String(raw)}）`);
    }
    if (typeof raw === "string") {
        const text = raw.trim().toLowerCase();
        if (text === "1" || text === "true") return true;
        if (text === "0" || text === "false") return false;
    }
    throw new Error(
        `config ${label} 需要 boolean 或 "0"/"1"/"true"/"false"（收到 ${String(raw)}）`,
    );
}

/**
 * 文本设置（`saveDir`）：config 优先（必须是非空字符串），params 回退，缺 ⇒ `fallback`。
 */
export function textSetting(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    key: string,
    fallback?: string,
    opts?: DomainIdOptions,
): string | undefined {
    const label = describe(opts !== undefined ? opts.domainId : undefined, key);
    const raw = configValue(domain, key);
    if (raw !== undefined) {
        if (typeof raw !== "string" || raw.trim() === "") {
            throw new Error(`config ${label} 必须是非空字符串（收到 ${String(raw)}）`);
        }
        return raw;
    }
    const text = paramOrUndefined(ctx.params, key);
    if (text === undefined) return fallback;
    return text;
}

/**
 * `expect` 的脚本名表归一：`string[]` / 逗号串 ⇒ `string[]`（裸名补 `.BIN`、元素两端 trim）。
 * 空 / 非字符串元素 / 给空 ⇒ **throw**（⛔ 不猜默认值）。
 *
 * @param value config 里的原值。
 * @param domainId 报错用的域 id。
 * @param key 报错用的 key（缺省 `expect`）。
 */
export function normalizeScriptList(value: unknown, domainId?: string, key?: string): string[] {
    const label = describe(domainId, key === undefined ? "expect" : key);
    const out: string[] = [];
    const push = (item: unknown): void => {
        if (typeof item !== "string" || item.trim() === "") {
            throw new Error(`config ${label} 的元素必须是非空字符串（收到 ${String(item)}）`);
        }
        const name = item.trim();
        out.push(name.endsWith(".BIN") ? name : name + ".BIN");
    };
    if (Array.isArray(value)) {
        for (const item of value) push(item);
    } else if (typeof value === "string") {
        for (const part of value.split(",")) {
            if (part.trim().length !== 0) push(part);
        }
    } else {
        throw new Error(`config ${label} 必须是 string[] 或逗号串（收到 ${typeof value}）`);
    }
    if (out.length === 0) {
        throw new Error(`config ${label} 给空了（要么不给，要么给 ["FIELD.BIN"]）`);
    }
    return out;
}

/**
 * `expect` 设置：config 优先（`normalizeScriptList`）；否则 params 逗号串；都没有 ⇒ **null**
 * （= 没给，默认值留给调用方 —— `load-save.ts` 与 `scenario-save10-field.ts` 的默认不同）。
 *
 * ★ params 全空（如 `","`）⇒ **`[]`**（不是 null）：与 `load-save.ts` 的旧行为逐字一致
 *   （`loadSave` 会对空 `expect` 响亮 throw）；`scenario-save10-field.ts` 自己把 `[]` 当"没给"。
 */
export function scriptListSetting(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    key: string,
    domainId?: string,
): string[] | null {
    const raw = configValue(domain, key);
    if (raw !== undefined) return normalizeScriptList(raw, domainId, key);
    const text = paramOrUndefined(ctx.params, key);
    if (text === undefined) return null;
    const out: string[] = [];
    for (const part of text.split(",")) {
        const name = part.trim();
        if (name.length === 0) continue;
        out.push(name.endsWith(".BIN") ? name : name + ".BIN");
    }
    return out;
}

/**
 * 存档槽：config 侧只判 `Number.isInteger`；params 侧 `Number(raw)`；空 ⇒ `fallback`。
 * **不做范围 / 负数校验**（范围真源 = `lib/chains/save.ts` 的 `MAX_SLOT`）。
 *
 * @param fallback params 没给时用它；省略 = `Number(params.slot)`（`load-save` 旧行为）。
 * @param domainId 报错用的域 id。
 */
export function slotSetting(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    fallback?: number,
    domainId?: string,
): number {
    const raw = configValue(domain, "slot");
    if (raw !== undefined) {
        if (typeof raw !== "number" || !Number.isInteger(raw)) {
            throw new Error(`config ${describe(domainId, "slot")} 必须是整数（收到 ${String(raw)}）`);
        }
        return raw;
    }
    const text = paramOrUndefined(ctx.params, "slot");
    if (text === undefined) {
        // ★ 逐字保留旧行为：load-save 的"没给"是 `Number(undefined)` = NaN（由 loadSave 响亮 throw）；
        //   `""` / 空白串是 Number("") = 0。当前没有调用方传 fallback（`load-save` / `gamedata-query`
        //   都传 `undefined`）⇒ 走 `Number(ctx.params["slot"])`；`scenario-save10-field` 自己硬编码
        //   `SLOT = 10`，不经过本函数。
        return fallback !== undefined ? fallback : Number(ctx.params["slot"]);
    }
    return Number(text);
}

/**
 * 文本列表设置（`gamedata.queries`）：**与 `scriptListSetting` 只差"不补 `.BIN`"**。
 *
 * · config 侧：`string[]`（逐项 `trim`、丢空），也接受**逗号串**（与 `normalizeScriptList` 同形 ——
 *   `--plugin-param` 的数组会被宿主压成逗号串，两种写法都要能用）；
 * · params 侧：逗号串（`trim`、丢空）；
 * · 都没有 ⇒ **`null`**（= 没给，默认值留给调用方）；给了但全空 ⇒ **`[]`**。
 *
 * ⛔ 不做后缀补全：查询串里的 `.` / `,` 都是内容（如 `skill@防御`），补 `.BIN` 会全部静默 miss。
 *
 * @param ctx RunCtx。
 * @param domain 域对象（不可用 = null）。
 * @param key 配置键。
 * @param domainId 报错用的域 id。
 */
export function textListSetting(
    ctx: RunCtx,
    domain: ConfigDomain | null,
    key: string,
    domainId?: string,
): string[] | null {
    const label = describe(domainId, key);
    const raw = configValue(domain, key);
    if (raw !== undefined) {
        if (Array.isArray(raw)) {
            const out: string[] = [];
            for (const item of raw) {
                if (typeof item !== "string") {
                    throw new Error(`config ${label} 的元素必须是非空字符串（收到 ${String(item)}）`);
                }
                const text = item.trim();
                if (text.length !== 0) out.push(text);
            }
            return out;
        }
        if (typeof raw === "string") {
            const out: string[] = [];
            for (const part of raw.split(",")) {
                const text = part.trim();
                if (text.length !== 0) out.push(text);
            }
            return out;
        }
        throw new Error(`config ${label} 必须是 string[] 或逗号串（收到 ${typeof raw}）`);
    }
    const text = paramOrUndefined(ctx.params, key);
    if (text === undefined) return null;
    const out: string[] = [];
    for (const part of text.split(",")) {
        const item = part.trim();
        if (item.length !== 0) out.push(item);
    }
    return out;
}
