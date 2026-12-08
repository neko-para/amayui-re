// scripts/plugins/lib/gamedata.ts —— **游戏数据查询库**（运行期按 id 读全局字符串池）
//
// 口径（用户 2026-12-05 新口径，见 `.tmp/gamedata-query/design-v2.md`）：
//   · 要查的数据都是**启动期加载、之后不覆写**的纯数据 ⇒ 读一次即可，不考虑"中途变化"；
//   · 游戏内检索**从索引（id）**出发，不做名称反查 ⇒ 本库**只按 id 查**；
//   · **不做字符映射**：日 ↔ 中不是双射，映射会混淆。`lookup` 返回的 `name` 就是**池里的引擎文本**
//     （例：`青銅導鍵`）；玩家看到的简体字形来自宿主主 face（插件侧 `font: "host"`，Amayui CN），
//     所以本库**没有** `display` / `toBin` / `toDisplay` / `findByName` / `list`。
//
// 读链：`ctx.read.global.get("string", raw)`（宿主负责 28 B 记录解包 + CP932 解码；
// `raw` = 全局字符串池下标，`operand(type 5, raw)` 的那个 raw，见 `data/spec/chapters/40-pools.md`）。
// 失败**原样向上抛**（宿主的 `TypeError`，消息里带 `code=bad_record` / `id_out_of_range` 等），
// ⛔ 不吞成空串 —— 否则"池没装好 / 记录坏了"会伪装成"这一格没有名字"。
//
// 类别 id 空间（`rawId = base + id`，id 从 1 开始）的唯一真源 = 本文件的 `KIND_INFO`；
// `tools/test/script-map.test.mjs` 的 `HEX_ALLOWED` 为此放行本文件（基址写成十六进制）。
// 逐数出处 = 旧仓 `amayui-toolkit/scripts/extract-metadata.mjs` 的地址算术（`id = raw − base`）：
// `.tmp/gamedata-query/survey-old.md` §2 / `.tmp/gamedata-query/design-review.md` §6。
//
// 口径 / 命令 / 局限：`docs/03-emulator/gamedata-query.md`。

import type { RunCtx } from "@amayui/lift-plugin";

/** 本库覆盖的四个名称类别。 */
export type GamedataKind = "item" | "building" | "unit" | "skill";

/** 一条查询命中；`name` = 池里的**引擎文本**（不是"显示用简体"）。 */
export interface GamedataEntry {
    readonly kind: GamedataKind;
    readonly id: number;
    /** 池下标 = `base + id`（`ctx.read.global.get("string", rawId)` 的那个 id）。 */
    readonly rawId: number;
    /** 池里的引擎文本（CP932 解码后的 UTF-8；字形由宿主主 face 决定）。 */
    readonly name: string;
}

/**
 * 每一类的 id 空间（`rawId = base + id`；id 从 **1** 开始）。
 *
 * `hardMax` = 结构 / 旧仓常量的上界（⛔ 不要拿旧 metadata 的 max 当 `hardMax`）。逐数出处（design-review §6）：
 *
 * · item：`0x18e40`；hardMax `4544` = `0x1a000−0x18e40`（旧仓魔法常量 `ITEM_ADDR_MAX`，
 *   落在"名止 / 说明串起"之间的空档里 —— **不是**名称表上界；item 说明串从 id 4801 起，
 *   所以 `lookup(item, 4801)` 必须被上界挡住）。
 * · building：`0x1f5ba`；hardMax `719` = `0x2cf`（旧仓 `id <= 0x2cf`），它**包含** id 302..587 的
 *   226 条 `【配置】…` / `【特殊】…` 标签（不是设施名 ⇒ 见 `lookup` 的 `【` 过滤）。
 * · unit：`0x17ab6`；hardMax `1000` = 副标题块尾 `0x17e9e−0x17ab6`（stride `0x3e8`）。
 * · skill：`0x1d4f4`；hardMax `999` = `0x1d8dc−0x1d4f4−1`（简述块从 id+1 起，stride `0x3e8`）。
 */
export const KIND_INFO: Record<GamedataKind, { base: number; hardMax: number }> = {
    item: { base: 0x18e40, hardMax: 4544 },
    building: { base: 0x1f5ba, hardMax: 719 },
    unit: { base: 0x17ab6, hardMax: 1000 },
    skill: { base: 0x1d4f4, hardMax: 999 },
};

/** 设施名里表示"标签"的前缀（`【配置】…` / `【特殊】…`）—— 以它开头的串不是设施名。 */
const BUILDING_TAG = "【";

/**
 * 运行时校验类别（类型层只有四个值，但调用方常从配置 / 命令行拿字符串）。
 * @param kind 类别（可能是任意字符串）。
 */
function kindInfo(kind: GamedataKind): { base: number; hardMax: number } {
    if (typeof kind !== "string" || !Object.prototype.hasOwnProperty.call(KIND_INFO, kind)) {
        throw new TypeError(`gamedata: 未知类别 ${String(kind)}（可用：${Object.keys(KIND_INFO).join(" / ")}）`);
    }
    return KIND_INFO[kind];
}

/**
 * 裸池读一条字符串 global（**不归类、不判空**）：`ctx.read.global.get("string", raw)`。
 *
 * ★ 失败**原样向上抛**（宿主的 `TypeError`，见文件头）；⛔ 不 catch 成空串。
 * ★ **防御性类型复核**（不是历史事实）：`GlobalKind::String` 的合同是返回字符串；这里再核一次类型，
 *   ⛔ 不让任何宿主把非字符串（数字 / undefined）混进 `name`（读失败本来就会抛，见上一条）。
 * @param ctx RunCtx。
 * @param raw 全局字符串池下标（= `KIND_INFO[kind].base + id`）。
 */
export function readString(ctx: RunCtx, raw: number): string {
    if (typeof raw !== "number" || !Number.isInteger(raw) || raw < 0) {
        throw new TypeError(`gamedata.readString: raw 需要非负整数（收到 ${String(raw)}）`);
    }
    const text: unknown = ctx.read.global.get("string", raw);
    if (typeof text !== "string") {
        throw new TypeError(`gamedata.readString: 宿主对 string raw=${raw} 返回了 ${typeof text}（不是字符串）`);
    }
    return text;
}

/**
 * 按 id 查一条：`rawId = base + id`。
 *
 * 没命中 ⇒ **`undefined`**（不是 throw）：id 非整数 / 不在 `1..hardMax`、读到空串、
 * 或 building 的串以 `【` 开头（那是标签，不是设施名）。读池失败仍照常抛出（见 `readString`）。
 *
 * @param ctx RunCtx。
 * @param kind 类别。
 * @param id 该类内部 id（1-based）。
 */
export function lookup(ctx: RunCtx, kind: GamedataKind, id: number): GamedataEntry | undefined {
    const info = kindInfo(kind);
    if (typeof id !== "number" || !Number.isInteger(id) || id < 1 || id > info.hardMax) return undefined;
    const rawId = info.base + id;
    const name = readString(ctx, rawId);
    if (name === "") return undefined;
    if (kind === "building" && name.startsWith(BUILDING_TAG)) return undefined;
    return { kind, id, rawId, name };
}
