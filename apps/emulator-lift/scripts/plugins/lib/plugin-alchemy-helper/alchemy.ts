// scripts/plugins/lib/alchemy.ts —— ALCHEMY **hover 配方解析**的共享逻辑
//
// ★ **不是 `--plugin` 入口**（`lib/` 永远不被当插件 id 解析；见 `../README.md` 的目录布局）：
//   只被 `../alchemy-helper.ts`（发行 HUD）与 `../routes/scenario-save17-alchemy.ts`（测试驱动）import。
//
// 干什么（一次解析 = "现在 hover 到哪条配方"）：
//   ① 先读**物品 id**（`ALCHEMY_ITEM_ID_GLOBAL_ID`）；为 0 再读**施設 id**（`ALCHEMY_FACILITY_ID_GLOBAL_ID`）；
//      两个都为 0 ⇒ `undefined`（= 没有 hover / 未命中列表行）。
//   ② 按 id 空间反查配方行（`findAlchemyRecipeRow`，`wantType` = **id 空间的一部分**）：
//      物品 ⇒ type 1；施設 ⇒ type 2。
//   ③ 名字：物品 ⇒ `lookup(ctx,"item",id)`；施設 ⇒ `lookup(ctx,"building",id)`（**两套 id 空间**，
//      数值会撞：`0x33` 两边都有，所以 kind 与 type 必须一起传）。
//   ④ 材料：`readAlchemyMaterials(ctx,row)`，每项补 `name = lookup(ctx,"item",matId)?.name ?? ""`
//      （材料恒为**物品 id**，施設材料不存在）。
//
// 硬口径：
//   · **读失败原样抛**（`readIntGlobal` / `lookup` 的 `TypeError`）—— ⛔ 不吞成 0 / 空串：
//     "池没装好 / 记录坏了"必须响亮，不能伪装成"这一格没有名字"。
//   · ⛔ 不在这里做显示决策（"(none)" / 截断 / 颜色属于 render）；本文件只给**读数**。
//   · ⛔ 不写任何 guest 状态（没有 `tick.edit` / `tick.input`）：hover 读是只读的。
//
// 数字真源：global id / 配方表基址 / 行范围全在 `../engine/globals/alchemy.ts`；本文件不写裸数字字面量
//   （`tools/test/script-map.test.mjs` 扫 `lib/`）。配方类型 `1` / `2` 的语义也登记在那里
//   （`ALCHEMY_RECIPE_TYPE_GLOBAL_ID` = `1` 物品配方 / `2` 施設配方），这里只起**名字**。

import type { RunCtx } from "@amayui/lift-plugin";

import type { GamedataEntry } from "../gamedata.ts";

import {
    ALCHEMY_FACILITY_ID_GLOBAL_ID,
    ALCHEMY_ITEM_ID_GLOBAL_ID,
    ALCHEMY_RECIPE_COUNT_GLOBAL_ID,
    ALCHEMY_RECIPE_MATERIAL_GLOBAL_ID,
    ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID,
    ALCHEMY_RECIPE_ROW_MAX,
    ALCHEMY_RECIPE_ROW_MIN,
    ALCHEMY_RECIPE_TYPE_GLOBAL_ID,
    ALCHEMY_STOCK_GLOBAL_ID,
} from "../engine/globals/alchemy.ts";
import { readIntGlobal } from "../engine/read.ts";
import { lookup } from "../gamedata.ts";

/** 配方类型：**物品**配方（`ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row] == 1`）。 */
export const ALCHEMY_RECIPE_TYPE_ITEM: number = 1;

/** 配方类型：**施設**配方（`ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row] == 2`）。 */
export const ALCHEMY_RECIPE_TYPE_FACILITY: number = 2;

/**
 * 一个材料槽的**完整读数**：`AlchemyMaterial`（id / 必要数 / 当前持有）+ `name`（物品名表文本）。
 *
 * ★ `name` 与 `lookup` 同口径：材料 id 不在 `1..hardMax` / 池里是空串 ⇒ `""`（⛔ 不是 `(none)`，
 *   那是 render 的显示选择）。
 */
export interface AlchemyMaterialInfo extends AlchemyMaterial {
    /** `lookup(ctx,"item",itemId)?.name ?? ""`（池里的引擎文本）。 */
    readonly name: string;
}

/** 一次 hover 的完整读数（`resolveAlchemyHover` 的返回值）。 */
export interface AlchemyHoverInfo {
    /** 命中的是哪个 id 槽：物品配方 `"item"` / 施設配方 `"building"`（= `gamedata` 的类别名）。 */
    readonly kind: "item" | "building";
    /** 成品 id（**十进制**；`0x33` 在这里是 51）。日志 / 面板用 `hex()` 印。 */
    readonly id: number;
    /** 反查到的配方行（**1-based**；`0` = 成品表里没找到 —— 见 `resolveAlchemyHover` 的说明）。 */
    readonly row: number;
    /** 配方类型（`1` 物品 / `2` 施設）。 */
    readonly recipeType: number;
    /** `lookup` 返回的池下标（`base + id`；没命中 ⇒ `0`）。 */
    readonly rawId: number;
    /** 池里的引擎文本；没命中 ⇒ `""`（render 自己决定怎么显示缺名）。 */
    readonly name: string;
    /** 材料（按槽序；每项带物品名）。 */
    readonly materials: readonly AlchemyMaterialInfo[];
}

/**
 * 按 id 空间解析一条配方（内部：`resolveAlchemyHover` 的两支都走它）。
 *
 * @param ctx RunCtx（只读）。
 * @param kind 物品 / 施設（= `gamedata` 类别名，也决定 `wantType`）。
 * @param id 成品 id（十进制）。
 * @param recipeType `1` 物品 / `2` 施設。
 */
function resolveRecipe(
    ctx: RunCtx,
    kind: "item" | "building",
    id: number,
    recipeType: number,
): AlchemyHoverInfo {
    const row = findAlchemyRecipeRow(ctx, id, recipeType);
    const entry: GamedataEntry | undefined = lookup(ctx, kind, id);
    // ★ row = 0 ⇒ 成品表里没有这条（例：tab≠0 的列表元素不是配方成品）⇒ **不读材料**
    //   （`readAlchemyMaterials(0)` 是越界 TypeError）。面板会显示 `row 0`，那是诚实的读数。
    const materials: AlchemyMaterialInfo[] = row === 0
        ? []
        : readAlchemyMaterials(ctx, row).map((m: AlchemyMaterial): AlchemyMaterialInfo => {
            const matEntry: GamedataEntry | undefined = lookup(ctx, "item", m.itemId);
            return {
                itemId: m.itemId,
                count: m.count,
                held: m.held,
                name: matEntry !== undefined ? matEntry.name : "",
            };
        });
    return {
        kind,
        id,
        row,
        recipeType,
        rawId: entry !== undefined ? entry.rawId : 0,
        name: entry !== undefined ? entry.name : "",
        materials,
    };
}

/**
 * 读"现在 hover 到哪条配方"：**先物品 id、为 0 再施設 id**，两个都为 0 ⇒ `undefined`。
 *
 * ★ 为什么先物品：tab 0 的 type-1 行只写 `ALCHEMY_ITEM_ID_GLOBAL_ID`（施設槽保持 0）；
 *   type-2 行走另一支、物品槽恒 0（两套 id 空间，见 `../engine/globals/alchemy.ts` 的 ALCHEMY 段）。
 * ★ **读失败原样抛**（`readIntGlobal` 的 TypeError）：调用方要响亮收口，⛔ 不要在这里 catch。
 *
 * @param ctx RunCtx（只读）。
 * @returns hover 读数的快照；没有 hover（两个槽都 0）⇒ `undefined`。
 */
export function resolveAlchemyHover(ctx: RunCtx): AlchemyHoverInfo | undefined {
    const itemId = readAlchemyItemId(ctx);
    if (itemId !== 0) return resolveRecipe(ctx, "item", itemId, ALCHEMY_RECIPE_TYPE_ITEM);
    const facilityId = readAlchemyFacilityId(ctx);
    if (facilityId === 0) return undefined;
    return resolveRecipe(ctx, "building", facilityId, ALCHEMY_RECIPE_TYPE_FACILITY);
}

// ============================== 从 guest-globals.ts 并入（B3）：材料读数 ==============================

/**
 * 一行配方的一个材料槽：`itemId` = 物品 id、`count` = 必要数（脚本 `6c1c86`）、
 * `held` = 当前持有（脚本 `8cebb[itemId]`；见 `ALCHEMY_STOCK_GLOBAL_ID`）。
 */
export interface AlchemyMaterial {
    readonly itemId: number;
    readonly count: number;
    readonly held: number;
}

/**
 * 读 ALCHEMY 的**物品 id**（`0` = 当前 hover 不是物品配方 / 没有 hover）。
 *
 * ★ tab 0 的 type-1 行（以及 tab 1/2 的列表元素）上它才是物品 id；tab 0 的 type-2 行里它恒为 0
 *   （那一行走 `ALCHEMY_FACILITY_ID_GLOBAL_ID`）。读失败不吞（见文件头）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 */
export function readAlchemyItemId(ctx: RunCtx): number {
    return readIntGlobal(ctx, ALCHEMY_ITEM_ID_GLOBAL_ID);
}

/**
 * 读 ALCHEMY 的**施設 id**（`0` = 当前 hover 不是施設配方 / 没有 hover）。
 *
 * ★ 它索引的是施設名表 `0x1F5BA` / 占地表 `0x704665`·`0x704539`，⛔ 不是物品 id（两套 id 空间数值会撞）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 */
export function readAlchemyFacilityId(ctx: RunCtx): number {
    return readIntGlobal(ctx, ALCHEMY_FACILITY_ID_GLOBAL_ID);
}

/**
 * 反查配方行：线性扫 `ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID[1..0x3E7]`，同时用类型表筛 id 空间。
 *
 * ★ 为什么必须线性扫：表里**没有反查表**，而且同一 id 可能同时是物品与施設的成品
 *   （例 `0x33` 命中 row 6 / type 1 与 row 110 / type 2）⇒ `wantType` 是 id 空间的一部分。
 * ★ 行号是 **1-based**、有效行有空洞 ⇒ 返回 `0` 表示"没找到"（不是"第 0 行"）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param itemId 成品 id（物品或施設，按 `wantType` 解释）。
 * @param wantType `1` = 物品配方、`2` = 施設配方（`ALCHEMY_RECIPE_TYPE_GLOBAL_ID[row]` 的取值）。
 * @returns 命中行号（1..0x3E7）；`0` = 没找到。
 */
export function findAlchemyRecipeRow(ctx: RunCtx, itemId: number, wantType: number): number {
    if (!Number.isInteger(itemId) || itemId <= 0) return 0;
    for (let row = ALCHEMY_RECIPE_ROW_MIN; row <= ALCHEMY_RECIPE_ROW_MAX; row += 1) {
        if (readIntGlobal(ctx, ALCHEMY_RECIPE_TYPE_GLOBAL_ID + row) !== wantType) continue;
        if (readIntGlobal(ctx, ALCHEMY_RECIPE_PRODUCT_GLOBAL_ID + row) === itemId) return row;
    }
    return 0;
}

/**
 * 读一行配方的材料（槽宽 4；**读到 id <= 0 停** —— 0 = 该槽空，不是"物品 0"）。
 *
 * ★ 数据层实际最多 3 个材料（**六份 ALINIT 并集**的 458 条有效行里 slot3 0 次使用；单份
 *   `ALINIT.BIN.txt` 是 346 行、slot 346/323/219/0 ⇒ 单存档可能只加载一部分），但表宽是 4 ⇒ 上界写 4。
 *   `d0f4` 是逐槽判 `0` 后跳过（`ALCHEMY.BIN.txt:2894`），对"前缀连续"的数据与 break 等价。
 * ★ **每个材料顺带读「持有」** `8cebb[itemId]`（见 `ALCHEMY_STOCK_GLOBAL_ID` 的注释）：
 *   面板那列是 `8cebb − 10b2b`，但 `10b2b` 恒 0 ⇒ 只读 `8cebb`。读失败照旧向上抛（⛔ 不吞成 0）。
 *
 * @param ctx RunCtx（需要 `ctx.read.global.get`）。
 * @param row 配方行号（1-based；越界 ⇒ TypeError，⛔ 不夹取）。
 * @returns 材料槽数组（可能为空）。
 */
export function readAlchemyMaterials(ctx: RunCtx, row: number): AlchemyMaterial[] {
    if (!Number.isInteger(row) || row < ALCHEMY_RECIPE_ROW_MIN || row > ALCHEMY_RECIPE_ROW_MAX) {
        throw new TypeError(
            `readAlchemyMaterials: row 越界（${String(row)}；合法 ${ALCHEMY_RECIPE_ROW_MIN}..${ALCHEMY_RECIPE_ROW_MAX}）`,
        );
    }
    const materials: AlchemyMaterial[] = [];
    for (let k = 0; k < 4; k += 1) {
        const itemId = readIntGlobal(ctx, ALCHEMY_RECIPE_MATERIAL_GLOBAL_ID + row * 4 + k);
        // 0 = 空槽（⛔ 不是"物品 0"）；负数没有观察，但它不能当池下标 ⇒ 同样停。
        if (itemId <= 0) break;
        const count = readIntGlobal(ctx, ALCHEMY_RECIPE_COUNT_GLOBAL_ID + row * 4 + k);
        const held = readIntGlobal(ctx, ALCHEMY_STOCK_GLOBAL_ID + itemId);
        materials.push({ itemId, count, held });
    }
    return materials;
}
