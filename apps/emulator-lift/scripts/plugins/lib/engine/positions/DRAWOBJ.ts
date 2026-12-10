// scripts/plugins/lib/engine/positions/DRAWOBJ.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 脚本 = `DRAWOBJ.BIN`；真源 = `tools/script-positions.json`（锚表：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径：`pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系；
//   ⛔ 别处不许裸写这些字面量（`tools/test/script-map.test.mjs` 扫 `lib/**`；本目录在 `HEX_ALLOWED` 里）。
//   ⛔ 不要在本文件里手改 —— `check` 逐字比较（红 = 忘了 `gen --write`）。

// ===========================================================================
// DRAWOBJ.BIN（doc: `docs/03-emulator/scripts/FIELD.md` §④/⑦ · 调用点全表见 `施加点`）
//
// ★ `DRAWOBJ` 是**点位精灵的唯一绘脚本**：全语料 4 处 `call-script 5117`（`RENDERMAP` #118、
//   `FIELD` #2722 / #9688、`RESETMAPAN` #1）都从这里进 ⇒ `field-point-visible` 只挂**它的入口**就够
//   （补 `50ff9f` 的 bit0）。`SETOBJ` 只在 `RENDERMAP` 里跑（#117）⇒ 那一趟进 DRAWOBJ 时派生位
//   已是重算值；入口施加 ⇒ 4 条路都成立。
//   ★ 这是**位置触发**（脚本内位置窗口），不是轮询；v2 用 `ctx.at({ script, pos: DRAWOBJ_ENTRY_LO })` ⇒ 每进一次 DRAWOBJ 一次。
// ===========================================================================

// **点位精灵绘制脚本的入口**（`DRAWOBJ.BIN` #0 `detach-texture 3aca 32` @`0x003C`）。
// `field-point-visible` 的 `fp:draw` 在这里补 `50ff9f` 的 bit0：它是**所有** `call-script 5117` 的唯一入口
// （4 处调用点：`RENDERMAP` #118 @`0x0B04`、`FIELD` #2722 @`0x0F034` / #9688 @`0x0392BC`、
// `RESETMAPAN` #1 @`0x0050`）⇒ 一条钩子覆盖全部调用者（含逐帧那条 `FIELD` #838 的 DRAWOBJ）。
// 触发点 = `ctx.at` 的**指令点**（`DRAWOBJ.BIN` 入口 `0x003C`），⛔ 不依赖 guest 读点。
// （DRAWOBJ 体内有 `peekMsg` 读点 pos `0x64` / `0x2C4`，只服务输入/泵，不影响本订阅；
//   它们都在第一条 `draw-texture`（#58 @`0x66C`）之前。）
export const DRAWOBJ_ENTRY_LO = 0x003c;
export const DRAWOBJ_ENTRY_HI = 0x06bc;

// **静态门的第一条读**（`eq (local-int c) (local-ptr 2) 1` @`0x03A0`）：它读的 dword =
// `eb5c1[map*50 + slot]`（视图里 `lookup-array-2d … 32 …` 的 `32` 是**十六进制** = 50）。
// ★ 门的结果落在 `local-int c`；写点在它下一格 `0x03BC`（`DRAWOBJ_GATE_WRITE`，见下一条）——
//   ⛔ 不要在这条上写 `c`（紧接的 `eq` 会把它覆盖成真实比较结果）；本锚只保留读数。
// 门的另外三腿：`511080[type]==3`、`flags&6==2`、`25c00[map*100 + row]` 的 bit `col`（实测为 1）。
export const DRAWOBJ_GATE_EQ = 0x03a0;

// **静态门的写点**（`and (local-int d) (local-int a) (local-int c)` @`0x03BC`）= 门 `eq` 的**下一条**。
// `field-point-visible` 订阅它并 `tick.edit.local.set(12, 1)`：`lift_instr_hook` 在**本条指令执行前**触发
// ⇒ 写发生在 `eq`（0x03A0）之后、`and` 读 `c` 之前 ⇒ 下一条 `and` 看到 c=1、静态门通过。
// ⛔ 不能在 `0x03A0` 上写 c：紧接的 `eq` 会立刻把它覆盖成真实比较结果。
// c（frame-local int 下标 12）在 0x3BC 之后到 0xA74 之前没有读者；下一次 eq 重写；不进存档。
export const DRAWOBJ_GATE_WRITE = 0x03bc;

// **动画 draw-texture**（`DRAWOBJ.BIN` #111 @`0x0BA8`）：`local-int 1` = type、`local-int 9` = handle
// （= `0x3A98 + 槽`；见 #23 的 `add (local-int 9) 3a98 (local-int 2)`）。
// 插件在这一拍读 `tick.local.int(1/9)` 把 `key → type` 映射成语义（宿主不按 type 打标）。
export const DRAWOBJ_ANIM_DRAW = 0x0ba8;

// **动画子程序的尾部追加点**（`DRAWOBJ.BIN` @`0x0C90`，一条 `8C jmp → 0xCC0 ret`）：
// 只在"目标可见"分支到达（`0x0C34 jcc` 的 local7 != 0）。scriptlet 的入口必须是 `0x8C jmp`，
// 所以 `plugin-text-probe` 用这个位置当注入点（见 `docs/03-emulator/plugin-script-bins/scriptlet-render.md` §1.3）。
export const DRAWOBJ_ANIM_TAIL = 0x0c90;

// **DRAWOBJ 入口后的第一条无条件 `8C jmp`**（`DRAWOBJ.BIN` @`0x0064`，`jmp label_0000008c`）：
// 紧接 `detach-texture 3aca 32`（20 B @0x3C）+ `mov (local-int 2) 1`（20 B @0x50），12 B 后到 `label_00000070`。
// ⇒ **每次 `call-script 5117` 都走**，与某个对象是否可见 / 是否动画无关。
// ★ 与 `DRAWOBJ_ANIM_TAIL`（只在可见动画对象的那支到达）的差别：这个 jmp 是**脚本级**入口；
//   `0x0C90` 只适合"跟着某个可见对象"的注入。
// ⚠ **它不是"每帧"入口**：FIELD 的绘制批并不每帧跑（实测 30 s / 313 个 Present 帧里
//   `DRAWOBJ.BIN` 只执行 2 次；相机 pan 时引擎用已有绘制表重绘）⇒ 需要每帧动作时不要拿它当帧钟。
export const DRAWOBJ_SCRIPTLET_JMP = 0x0064;
