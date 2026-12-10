// scripts/plugins/lib/scene/ALCHEMY.ts —— ALCHEMY 界面坐标的**唯一**真源（2026-12-05）
//
// ★ 坐标系 = **1280×720 参考系**（与 `cursor_map.h` 的映射同一套；本文件不做第二次换算）。
// ★ 只登记有来源的点（读数 / 普查），⛔ 不按"看起来对称"补：
//   · `workshopPoint` = REIGN **最下面那排固定 UI 的按钮 7（STUDIO / 工房）**。它是**固定 UI**，
//     **不随相机移动**（hittest `i12e` 用的是裸屏幕坐标 + 脚本入口写死的框表），⛔ **不是地图格**。
//     点它 ⇒ 脚本写 `global 0 = 7` ⇒ SYSTEM4 换屏 ⇒ STUDIO ⇒ ALCHEMY
//     （机制 / 按钮几何 / `(1125,680)` 命中 7 的算术见 `docs/03-emulator/scripts/REIGN.md` §输入点）。
//   · `firstRecipe` = 主列表**当页第 0 行**的命中框（ALCHEMY 的鼠标回调命中测试；行高 / 行 y 起点
//     的读数见 `ALCHEMY.md` §输入点）。⚠ 它只证明"页内第 0 行"，不证明"列表全局第 1 条"
//     （页号由 `local b7e0` 决定；换页后同一坐标是另一条）。
//   · `debugLayer` = 本轮调试 layer 的框（用户口径：在右侧画一层，填读到的成品 id / 行号 / 材料）。
//     它与 ALCHEMY 自己画的两个右侧块**都不是同一个东西**（见下两条）。
//   · `materialPanel` / `facilityPreview` = ALCHEMY **自己画**的两个右侧块（静态普查读数）：
//     材料面板 `d0f4` `(830,46) 411×200`（配方材料）与施設 footprint 预览 `f02c` `(886,292) 316×165`
//     （**不是配方树**）。见 `ALCHEMY.md` §输入点。
//   · `hoverAway` = hover 离开点（**本路由选点**：列表外；引擎没有 leave 边沿，未命中才清选择）。
//   · `backButton` = 右下「戻る」的命中点（ALCHEMY 唯一一条 `i12e` 的第 4 项；点击 ⇒ 脚本 `exit`
//     ⇒ 父脚本 STUDIO ⇒ 换屏回 REIGN。推导与 run 读数见常量注释 + `ALCHEMY.md` §输入点）。
// ⛔ 本文件不写位置 / global 的数字字面量（真源在 `../positions/ALCHEMY.ts` / `../globals/*.ts`）。

/** REIGN 固定 UI 底排**按钮 7（STUDIO）**：点它 ⇒ `global 0 = 7` ⇒ STUDIO ⇒ ALCHEMY。**不是地图格。** */
export const ALCHEMY_WORKSHOP_POINT = { x: 1125, y: 680 } as const;

/** 主列表当页第 0 行的命中框（hover 一条配方；成品物品 id 由脚本写进 global）。 */
export const ALCHEMY_FIRST_RECIPE = { x: 370, y: 205 } as const;

/** 调试 layer 的框（右侧；`render` 只画在窗口档；**不是** ALCHEMY 自己的面板）。 */
export const ALCHEMY_DEBUG_LAYER = { x: 840, y: 260, w: 380, h: 180 } as const;

/**
 * `alchemy-helper` 的**旧 INFO 按钮**矩形（1280×720；面板下方 `140×28`，中心 `(910,462)`）。
 *
 * ⚠ **已从 HUD 移除**（2026-12-06：HUD 改成"每个材料一行 + 一行的 `[资料]` 按钮"，
 * 见 `ALCHEMY_HELPER_MATERIAL_BUTTONS`）：`alchemy-helper.ts` **不再画它、也不再接受它的点击**。
 * 保留常量只为两件事：① `tools/test/script-map.test.mjs` / `tsc` 里旧驱动
 * `routes/scenario-save17-alchemy-helper-info.ts` 仍 import 它（该驱动因此**已失效**：按钮不存在，
 * 它会停在 `driver:info` 的 `gate timeout`）；② 记录那个坐标曾经的含义。
 * ⛔ 不要在新的消费方里用它。
 */
export const ALCHEMY_HELPER_INFO_BUTTON = { x: 840, y: 448, w: 140, h: 28 } as const;

/**
 * `alchemy-helper` 材料行 HUD 的**标题**位置（1280×720；面板 `ALCHEMY_DEBUG_LAYER` 内左上）。
 * ★ 只画标题（可选）与"每材料一行"；⛔ 不再画 need / held / rawId / expect（用户口径 2026-12-06）。
 */
export const ALCHEMY_HELPER_TITLE = { x: 850, y: 272 } as const;

/** 材料行之间的**行距**（标题下沿 → 第一行 → 第二行 …；也是每行按钮的 `y` 步长）。 */
export const ALCHEMY_HELPER_MATERIAL_LINE = 30;

/**
 * 材料行的 **`[资料]` 按钮矩形表**（1280×720；**下标 = 材料槽序**，与 `panel.materials[i]` 一一对应）。
 *
 * 来源 = 用户口径：面板 `(840,260,380,180)` 内、每行右端一个 `72×24` 的小按钮
 * （`x = 1120` 起 ⇒ 右沿 1192，距面板右沿 1220 留 28 px）；`y` 步长 = `ALCHEMY_HELPER_MATERIAL_LINE`。
 * ★ **为什么是 3 个**：数据层**最多 3 个材料**（`lib/plugin-alchemy-helper/alchemy.ts` 的 `readAlchemyMaterials`：
 *   6 份 `ALINIT` 并集的 458 条有效行里 slot3 **0 次**使用）⇒ 3 个矩形覆盖全部材料；只有 2 个会让
 *   第 3 个材料**没有按钮**（= "每个材料一行都能点"这条要求破洞）。
 * ★ 点击判据在**插件自己**手里：ALCHEMY 的输入回调读出光标 / 按钮位（`lib/guest-input.ts`），
 *   落在第 `i` 个矩形内且左键 `0 → 1` ⇒ 把 `panel.materials[i].itemId` 记成待跳材料。⛔ 不是 ALCHEMY 的 hittest。
 */
export const ALCHEMY_HELPER_MATERIAL_BUTTONS = [
    { x: 1120, y: 300, w: 72, h: 24 },
    { x: 1120, y: 330, w: 72, h: 24 },
    { x: 1120, y: 360, w: 72, h: 24 },
] as const;

/** hover 离开点（移走后脚本对列表行做未命中 ⇒ 面板收起）。 */
export const ALCHEMY_HOVER_AWAY = { x: 640, y: 650 } as const;

/**
 * 右下「戻る」按钮的**命中点**（2026-12-05 取证；静态表 + run 读数）。
 *
 * 来源 = ALCHEMY 的**唯一**一条 `i12e`（`ALCHEMY.BIN.txt` 的 `label_0000d70`，第 210 行）的第 **4** 项：
 *   · 框表第 4 项（slot `0x15`）= `[0, 0x47, 0, 0x2d]`；基准平面 `bx[4]=0x479`、`by[4]=0x24c`
 *     ⇒ 命中矩形 `x ∈ [0x479, 0x479+0x47]`、`y ∈ [0x24c, 0x24c+0x2d]` = **`[1145,1216] × [588,633]`**；
 *   · 同一按钮的绘制是 `label_000098e4` 的 `draw-texture 2c8 … 0x477 0x24a 0x4b 0x31`
 *     （= `1143..1218 × 586..635`）⇒ 命中矩形是它内缩 2 px，逐边吻合。
 * ⇒ 中心 `(1180,610)`。★ 旧驱动试的 `(1204,650)` 落在按钮**下沿之外 15–17 px** ⇒ 负对照（点不到）。
 *
 * 点击分支 = `label_00002534` → `label_000028a8`（`3f7==4`）：`a3141` 与 `708ad8` **不同时为 0**
 * ⇒ `3f4=1`（主轮询体退出）⇒ 脚本 `exit` ⇒ 回 `STUDIO.BIN`（父脚本）⇒ 换屏；两者都为 0 时只响一声
 * 提示音（run 读数见 `docs/03-emulator/scripts/ALCHEMY.md` §输入点）。
 */
export const ALCHEMY_BACK_BUTTON = { x: 1180, y: 610 } as const;

/**
 * **模式按钮**（製作 / 分解 / 強化）的命中框 + 中心（1280×720；半开区间 `[x, x+w) × [y, y+h)`）。
 *
 * 来源 = ALCHEMY 的**唯一**一条 `i12e`（`label_0000d70`，`ALCHEMY.BIN.txt:210`，`pos 0xEBC`）的
 * **第 0 / 1 / 2 项**（`3f7 = 0/1/2`；`3f7 = 3` 是上方的「装備変更」，**不是**模式 —— 见
 * `ALCHEMY_EQUIP_BUTTON`）：
 *   · 框表 `local 5 + 4n`（`:72-114`）第 0/1/2 项 = `[0, 0x79, 0, 0x33]`；
 *   · 横基准 `bx[0..2] = 0x30`、纵基准 `by = 0x1CC / 0x208 / 0x244`（`:115-124`）；
 *   · 补偿四元组 `local 1..4` 无写者 ⇒ 恒 0 ⇒ 命中矩形 = `[bx, bx+槽宽] × [by, by+槽高]`（闭区间）。
 * ⇒ 闭区间 `[0x30,0xA9] × [0x1CC,0x1FF]`（製作）/ `× [0x208,0x23B]`（分解）/ `× [0x244,0x277]`（強化）；
 * 半开写法 = `w = 0x7A`、`h = 0x34`（⛔ 写**像素数**，与 `REIGN_BOTTOM_BUTTONS` 同口径）。
 * 热区比贴图**内缩 2 px**（贴图 dst `(0x2E, 0x1CA+i*0x3C)`、尺寸 `0x7D×0x36`，`:2271`）。
 *
 * ⚠ 切换模式 = 写 `local 11ad3`（`0x26CC`）；**不要**用 `3f7` 当模式读 —— 它每次鼠标移动都变。
 * HUD 的显示门 = `ALCHEMY_MODE_LOCAL_ID === ALCHEMY_MODE_CRAFT`（`alchemy-helper.ts`）。
 */
export const ALCHEMY_MODE_BUTTONS = {
    /** 第 0 项：製作一覧（`11ad3 = 0`）。 */
    craft: { rect: { x: 48, y: 460, w: 122, h: 52 }, center: { x: 109, y: 486 } },
    /** 第 1 项：分解一覧（`11ad3 = 1`）。 */
    dismantle: { rect: { x: 48, y: 520, w: 122, h: 52 }, center: { x: 109, y: 546 } },
    /** 第 2 项：強化一覧（`11ad3 = 2`）。 */
    enhance: { rect: { x: 48, y: 580, w: 122, h: 52 }, center: { x: 109, y: 606 } },
} as const;

/**
 * **装備変更**按钮（三个模式按钮的正上方；`3f7 = 3`，**不是模式项**）。
 *
 * 同一条 `i12e` 的第 3 项：框表 `[0, 0x87, 0, 0x3B]` + 基准 `(0x29, 0x16C)`
 * ⇒ 闭区间 `[0x29,0xB0] × [0x16C,0x1A7]`、半开 `w = 0x88`、`h = 0x3C`；中心 `(0x6D,0x18A)`。
 * 点它走 `0x2794` 块：写 `global 93465 = 3` → `call-script FELLOW`（**不改 `11ad3`**）。
 * ⛔ 不要把它混进 `ALCHEMY_MODE_BUTTONS`（它不切模式；从 FELLOW 回来仍是原模式）。
 */
export const ALCHEMY_EQUIP_BUTTON = {
    rect: { x: 41, y: 364, w: 136, h: 60 },
    center: { x: 109, y: 394 },
} as const;

/**
 * ALCHEMY 的**材料面板**（`label_0000d0f4` @ `pos 0xD0F4`；tab 0 的矩形，画 3 个材料槽）。
 * ★ 用途 = **文档 / 后续消费者的坐标真源**（当前无运行期消费：本路由的 layer 是独立覆盖层，
 *   不读也不画 ALCHEMY 自己的面板）。
 */
export const ALCHEMY_MATERIAL_PANEL = { x: 830, y: 46, w: 411, h: 200 } as const;

/**
 * ALCHEMY 的**施設 footprint 预览**（`label_0000f02c` @ `pos 0xF02C`；菱形格 = 占地 W×H）。
 * ⛔ **不是配方树**：配方材料在 `d0f4` 的材料面板里。
 * ★ 用途 = **文档 / 后续消费者的坐标真源**（当前无运行期消费）。
 */
export const ALCHEMY_FACILITY_PREVIEW_PANEL = { x: 886, y: 292, w: 316, h: 165 } as const;
