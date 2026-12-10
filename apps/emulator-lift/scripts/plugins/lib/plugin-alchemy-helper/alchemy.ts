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
// 数字真源：global id / 配方表基址 / 行范围全在 `./guest-globals.ts`；本文件不写裸数字字面量
//   （`tools/test/script-map.test.mjs` 扫 `lib/`）。配方类型 `1` / `2` 的语义也登记在那里
//   （`ALCHEMY_RECIPE_TYPE_GLOBAL_ID` = `1` 物品配方 / `2` 施設配方），这里只起**名字**。

import type { RunCtx } from "@amayui/lift-plugin";

import type { GamedataEntry } from "../gamedata.ts";
import type { AlchemyMaterial } from "../guest-globals.ts";

import { lookup } from "../gamedata.ts";
import {
    findAlchemyRecipeRow,
    readAlchemyFacilityId,
    readAlchemyItemId,
    readAlchemyMaterials,
} from "../guest-globals.ts";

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
 *   type-2 行走另一支、物品槽恒 0（两套 id 空间，见 `./guest-globals.ts` 的 ALCHEMY 段）。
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

