// scripts/plugins/lib/script-positions.ts —— **生成物**（由 tools/script-positions.mjs 生成，⛔ 别手改）
//
// 真源 = `tools/script-positions.json`（**锚表**：基线指令窗口 + 基线行序 ⇒ 补丁后 `pos`）。
// 怎么查：`pnpm tools script-positions explain <NAME>`（锚 → 命中的补丁后指令 → `pos`）。
// 怎么改：改锚表（或改 `data/translations/patch.json` 之后）跑
//         `pnpm tools script-positions gen --write`；`pnpm tools script-positions check` 红 = 忘了 gen。
// 字段语义 / 不变量：`pnpm tools script-positions describe`；说明书：`tools/script-positions.md`。
//
// 口径（下面每条数值都由"锚 + 补丁后视图"现算，⛔ 不要在这个文件里手改）：
//   1. `pos` = **脚本体内绝对字节偏移**，与 `dist/views/data/<NAME>.BIN.txt` 的 `label_%08x` 同坐标系
//      （`pos = 0x3C + Σ(4+argc*8)`；推导与实测见 `docs/03-emulator/input-plan.md` §2.6 / §2.8）。
//   2. 命名：`<SCRIPT>_<用途>_LO` / `_HI`（**半开区间** `[LO,HI)`）或 `<SCRIPT>_<用途>_POS`（单点）。
//      `<SCRIPT>` = 宿主 marker 的**裸名**（`TITLE` / `SBUNKI` / …）—— 这是位置表的命名，**不是** trigger 的
//      `script` 参数：C1 的门是精确 `==`，那边必须写带 `.BIN` 的宿主拼写（见 `save.ts` 头）。
//   3. ⛔ **别处不许再裸写这些字面量**。`scripts/plugins/lib/*.ts`（除本文件与 `guest-globals.ts`）里出现
//      `0x…` 字面量 ⇒ `tools/test/script-map.test.mjs` 红（它**剥注释**后扫，所以头注释里印区间是允许的）。
//      新增一条位置的正确做法：把锚加进 `tools/script-positions.json`，再 `gen --write`（消费方 `import` 名字）。
//
// 收录判据：**有读数支撑**（门命中 / 采样读数 / 清单行号旁证三者之一），且**当前有消费方或作负对照**。
//   · 出处 / 重复定义 / 名字映射 / `<待核>` 全在 `.tmp/script-map/provenance.md`（那只是取证台账，不参与运行）。
//   · 本文件**不收**：`<待核>` 且当前没有任何 lib 消费方的条目 —— `SBUNKI_CLICK_OLD`（0x09F8 旧窗口）、
//     `SC0000_LOAD_STOP`、`SC4000_FIRST/SECOND/TEXT/TEXT2/TEXT3/TEXT4`、`BUNKI_DIALOG`。
//     它们只被 `.plan` 当字面量用（不入 JS），清单与「为什么没收」见 provenance §4 第 1 / 5 条。
//   · 坐标（`1070,480` / `300` / `640,323` / `690,323` / `1220,45` / `640,517` …）**不是** `pos`，
//     ⛔ 不要塞进本文件（它们属于 1280×720 参考系；台账见 provenance §6）。
//   · **SN0000.BIN 的 10 个常量已移出本表**（8/10 不在补丁后指令网格上）—— 重锚之后再回来，见
//     `tools/script-positions.md` 的「未做 / 待核」。
//
// 坐标系的**唯一例外**：`SC0000` / `SC4000` / `BUNKI` 的位置值绑**安装修订版**（`links/raw` 与
// `links/install` 的清单差 `+0x20` / `−0x1C`，见 `docs/03-emulator/scripts/SC0000.md`）⇒ 换安装树会
// **静默不命中**。本文件目前不含这三个脚本（理由见上）。

// ===========================================================================
// TITLE.BIN（doc: `docs/03-emulator/scripts/TITLE.md`）
// ===========================================================================

// 回调体的输入段 = **吃 click 的窗口**（门 15/15；区间上界到 `read-mouse-button` 末尾 `0x514`+3 字）。
export const TITLE_INPUT_CALLBACK_LO = 0x0460;
export const TITLE_INPUT_CALLBACK_HI = 0x0520;

// 主轮询体（`get-input-type` + `sleep 1` + `jmp`）：门会命中但**点击无效** —— "假阳性"的来源。
export const TITLE_POLL_LO = 0x039c;
export const TITLE_POLL_HI = 0x0460;

// 出口段（轮询期**永不执行**）⇒ 负对照门（3/3 `fired=0` + `pending=5` + exit 5）；⛔ 不要当正门。
export const TITLE_EXIT_NEVER_LO = 0x388c;
export const TITLE_EXIT_NEVER_HI = 0x38a4;

// 回调体第一句 `call` 的 `i20c` 块入口（稳态采样 23/40 落在这里；控制层 `pause` 用它）。
export const TITLE_I20C_POS = 0x3844;

// ===========================================================================
// GAMESTART.BIN（doc: `docs/03-emulator/scripts/GAMESTART.md`）
// ===========================================================================

// 回调体的输入读段（回调入口 + `call 0x0680` 整条读输入链）= 吃 click 的窗口（门 7/7 + 配方侧 15/15）。
export const GAMESTART_INPUT_READ_LO = 0x0664;
export const GAMESTART_INPUT_READ_HI = 0x0724;

// 主轮询体：采样最常落在这里（24/47），但它**不是**输入读段。
export const GAMESTART_POLL_LO = 0x05d8;
export const GAMESTART_POLL_HI = 0x0664;

// 回调体第一句 `call 0x50b0` 的 `i20c` 块：**备选**点击门（门 1/1 + 控制层直投 2/2；1 次 run 不够）。
export const GAMESTART_I20C_LO = 0x50b0;
export const GAMESTART_I20C_HI = 0x50b4;

// ===========================================================================
// FELLOW.BIN（doc: `docs/03-emulator/scripts/FELLOW.md`）
// ===========================================================================

// 输入读段（`read-mouse-pos`@0x1684 + `read-mouse-button`@0x1698）★ **推荐门**：窄、点得进去（4/4）。
export const FELLOW_READ_INPUT_LO = 0x1684;
export const FELLOW_READ_INPUT_HI = 0x16a4;

// 整个回调体（入口 → `read-mouse-button` 末尾）：门可用、点击也生效（1/1）。
export const FELLOW_CALLBACK_LO = 0x15a8;
export const FELLOW_CALLBACK_HI = 0x16a4;

// 回调体前半（`call 0x1600` / `eq,jcc` / `call-frame 1c` / `i20c`）：也能吃 click（1/1，反直觉）。
export const FELLOW_CALLBACK_HEAD_LO = 0x15a8;
export const FELLOW_CALLBACK_HEAD_HI = 0x1600;

// 主轮询体：门命中、click 也施加，但**点击不生效** ⇒ 负对照（exit 5）。
export const FELLOW_POLL_LO = 0x1570;
export const FELLOW_POLL_HI = 0x15a8;

// 回调体末尾 `i20c` 单点（稳态采样 16/45；控制层 `pause` 用它）。
export const FELLOW_I20C_POS = 0x15f8;

// ===========================================================================
// SAVE.BIN（doc: `docs/03-emulator/scripts/SAVE.md`）
// ===========================================================================

// 回调体（入口 → `read-mouse-button` 末尾）。★ **保存屏与加载屏共用这一条**（门 3/3：保存 2/2 + 加载 1/1）
// ⇒ 位置谓词区分不了"保存屏 / 加载屏"，那要靠 `(global-int a9cb)`（REQ-01M7J97QY66KMP5SBPCTR0S3TP）。
export const SAVE_INPUT_CALLBACK_LO = 0x1104;
export const SAVE_INPUT_CALLBACK_HI = 0x11c4;

// 主轮询体（`get-input-type` / `sleep 1`@0x10EC / `jmp 0xFF4`）：采样 75/75 落在这里；**没当过门**。
export const SAVE_POLL_LO = 0xff4;
export const SAVE_POLL_HI = 0x1104;

// 回调体第二句 `call` 的被调方块入口（`emu-ctl screenshot` frame=523 · `script=SAVE.BIN pos=0xB39C`）。
// 稳态采样常落在它；**不是门**。
export const SAVE_B39C_BLOCK_POS = 0xb39c;

// ===========================================================================
// SBUNKI.BIN（无 doc；正文散见 `docs/03-emulator/scripts/SC0000.md` 第 2–3 轮 / `plugin-runtime.md` §4.6）
//
// ★ 确认框「要读取吗？」上有**三个相邻但语义不同**的段，别再把它们混成一个"点击窗口"：
//     [0x09A4,0x09F8) 轮询体        —— 对话框已起来、等输入，**点击在这里被吞**
//     [0x0AF8,0x0B18) 读输入段      —— 在**读段里**点也被吞 ⇒ 只适合当"第二道确认"的回环门
//     [0x0B18,0x0C58) 读段之后      —— ★ **吃 click 的窗口**（trace 3/3 被消费）
//   ⚠ 已被取代的"旧窗口" `[0x09F8,0x0B18)`：落点多数在 `0x0AF8`（读段首）⇒ 点击被吞、链停在那里
//     （`REQ-01M7W2X81F1ASB488EJFQGMQSH` 的签名：`gate timeout (load:field-2)`）。
//     它**不在本文件**（`<待核>` 且没有 lib 消费方；3 份 `.plan` 仍以字面量用它 —— provenance §4 第 1 条）。
// ===========================================================================

// 主轮询体（对话框已起来、在等输入）：**点击在这里被吞**。
export const SBUNKI_POLL_LO = 0x09a4;
export const SBUNKI_POLL_HI = 0x09f8;

// 确认框的**读输入段**（`read-mouse-pos`@0x0AF8 / `read-mouse-button`@0x0B0C）：在读段里点**也被吞**。
// `save.js` 拿它当"第二道确认"回环门（`load:confirm2`：落在这里 ⇒ 再点 690,323）。
export const SBUNKI_CONFIRM_READ_SEG_LO = 0x0af8;
export const SBUNKI_CONFIRM_READ_SEG_HI = 0x0b18;

// **读段之后** = 吃 click 的窗口（`save07-battle.plan` 的 trace：3/3 被消费，落点 0xB18/0xB34/0xB70）。
// ★ 与旧窗口 `[0x09F8,0x0B18)` 的关系：旧窗口**跨进**读段 ⇒ 落点常在 0x0AF8 被吞；本条整体在读段之后。
export const SBUNKI_CONFIRM_CLICK_LO = 0x0b18;
export const SBUNKI_CONFIRM_CLICK_HI = 0x0c58;

// 第三次回调里"抬起那一拍"走到的块（`b&1` 清、`b&4` 过 ⇒ 进 0x0F60；`0x1040` 是跳转目标）。
export const SBUNKI_BUTTON_UP_LO = 0x0f60;
export const SBUNKI_BUTTON_UP_HI = 0x1040;

// 确认动作块（"はい"真正生效那一段）：第 3 轮 `load24` 通过（`steps=12 fired=4 pending=0`）。
// ⚠ 第 2 轮 8 s 到期 ≠ 矛盾：那时"输入施加形状"还没修好（`SC0000.md`）。
export const SBUNKI_CONFIRM_ACTION_LO = 0x30ac;
export const SBUNKI_CONFIRM_ACTION_HI = 0x32e8;

// ===========================================================================
// FIELD.BIN（doc: `docs/03-emulator/scripts/FIELD.md`；主轮询体的读数 = `save07-battle.plan` 头的 `--input-plan-trace`，每 100 ms 采样）
//
// ★ `FIELD_MAIN_LOOP` = 进图完成、开始等输入（`field-point-visible` **不用它**；仍归
//   `scenario-save07-battle.js` / `scenario-save10-field.js` 那两个复现入口）。
// ★ setmap 的两个返回点（`call-script 511a` = SETOBJ 之后）**不在本表**：它们写在
//   SETOBJ 之后、但同一渲染帧的 `RENDERMAP` 里 `SETOBJ` 会 `fill-zero 50ff9f` 重算 ⇒
//   在那里补的位必被抹掉（`field-point-visible` 的钩子因此挂在 `DRAWOBJ` 入口，见 DRAWOBJ 段）。
// ===========================================================================

// 主轮询体（地图就绪、在等输入）。门 = 读档完成后"地图在跑"（无 3× 独立读数）。
export const FIELD_MAIN_LOOP_LO = 0x579c;
export const FIELD_MAIN_LOOP_HI = 0x5860;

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

// ===========================================================================
// REIGN.BIN（无 doc；读数 = `scripts/recipes/fellow-switch.plan` 的 ④ + 该文件头的取证口径）
//
// ★ 两段，都有消费方（`../scenario-fellow-switch.js` 的右键那一步）：
//   回调体 → **它这一趟的读输入段** 才是点的那一拍（`[0x2214,0x2234)`）——
//   按下落在**回调尾**，抬起要等之后两个 KeyLevel 读点 ⇒ 按下跨过了一个完整回调
//   （这正是 `.plan` 当年 `mouse_down` → 门 → 门 → `mouse_up` 想要的那个形状）。
// · 主轮询体 `[0x1FF4,0x2048)` **不在本表**：`.plan` 用它当"按下已经跨过一整帧"的中间门，
//   而插件这条路上没有"按下 / 抬起"两个可分开的接口（`ctx.input.down/up` 不施加 ——
//   `src/ui/intent_executor.cpp` 的 `MouseDown`/`MouseUp` 是 C1 的不施加档）
//   ⇒ 中间门没有消费方 ⇒ 按本文件头的收录判据不导出。
// ===========================================================================

// 回调体（入口 → 它那一段输入读完）：目录屏就绪 = 右键那一步的**前置**门（不是点的那一拍）。
export const REIGN_CALLBACK_LO = 0x2048;
export const REIGN_CALLBACK_HI = 0x2234;

// 回调体尾的**读输入段**：★ 右键就在这一拍提交（见上：让按下跨过回调边界；实测读数见消费方文件头）。
export const REIGN_READ_INPUT_LO = 0x2214;
export const REIGN_READ_INPUT_HI = 0x2234;

// ===========================================================================
// SETTOOLLIST.BIN（无 doc；**没有**取证过的位置区间）
//
// 它在复现链里只当**脚本身份**用（切换的转场：`click` → `SETTOOLLIST` → 回 `FELLOW`），
// 走 `afterScript`，不需要 `pos` ⇒ 本表**不收**它（⛔ 也不要为了整齐编一个区间）。
// ===========================================================================

// ===========================================================================
// SELACT.BIN（无 doc；读数同上）
// ===========================================================================

// 主轮询体（`get-input-type` + `sleep 1` + `jmp 0x834`）= 「決定」那一屏
//（实测：结束回合后 ~3 s 在 0x44EC、~13 s 落到 0x0870）。
export const SELACT_MAIN_LOOP_LO = 0x0834;
export const SELACT_MAIN_LOOP_HI = 0x08c0;

// ===========================================================================
// BTL.BIN（无 doc；读数 = `save07-battle.plan` ⑧ / 清单行 975–977）
// ===========================================================================

// 战斗主循环（`poll-input` + `wait`）：等主循环 = 等"加载完、战斗在跑"。
export const BTL_MAIN_LOOP_LO = 0x4a84;
export const BTL_MAIN_LOOP_HI = 0x4ae4;

// ===========================================================================
// ROOM.BIN（doc: `docs/03-emulator/scripts/INFO.md` §输入点；清单行 166-168）
// ===========================================================================

// 回调体 `label_00000a08` 的读输入段（`read-mouse-pos` + `read-mouse-button`）= 吃 click 的窗口。
// 2026-12-05 run 读数：进屏后 4 s 时脚本还停在回调登记行（pos=2500），这一步之前点会落进 `poll-input` 被丢掉。
export const ROOM_READ_INPUT_LO = 0x0a8c;
export const ROOM_READ_INPUT_HI = 0x0aac;

// ===========================================================================
// INFO.BIN（doc: `docs/03-emulator/scripts/INFO.md` §位置区间）
// ===========================================================================

// 回调体的读输入段（`i2fc` → `read-mouse-button`）= 吃 click 的窗口；`INFO.md` §位置区间 A 的同一区间。
export const INFO_READ_INPUT_LO = 0x0684;
export const INFO_READ_INPUT_HI = 0x070c;

// ===========================================================================
// INFOIT.BIN（doc: `docs/03-emulator/scripts/INFOIT.md` §位置区间）
//
// ★ 2026-12-06 新增五个锚，服务 `alchemy-helper` 的「材料行 → 跳到该材料的 tab/行」：
//   `INFOIT_SCRIPTLET_JMP_POS` = 主循环尾的 `jmp label_000005ac`（scriptlet 的唯一入口；每轮都走），
//   然后是三个**绘制函数入口** + 一个**页几何函数入口** —— 全部按 `callGuest` 直接调（它们各自以 `ret` 结束）。
//   ⛔ 它们的相邻关系是**静态网格**读数（视图 `:86` / `:627` / `:1302` / `:1508` / `:1553`），不是 run 读数。
// ===========================================================================

// 回调体的读输入段（`i2fc` → `read-mouse-button`）= 吃 click 的窗口；`INFOIT.md` §位置区间 A 的同一区间。
export const INFOIT_READ_INPUT_LO = 0x0670;
export const INFOIT_READ_INPUT_HI = 0x06f8;

// INFOIT **主轮询体**尾的 `jmp label_000005ac`（视图 `:86`；`pos 0x62C`）—— scriptlet POC 的入口点。
// 它是 `0x8C jmp` + 操作数 type 0（raw）⇒ 宿主可以把它改写成"跳到 scratch 页"，payload 尾条再
// `jmp` 回**原目标** `label_000005ac`（主轮询体入口）⇒ 本脚本的循环照旧。
// ★ 每轮轮询都执行（`get-input-type` / `eq,jcc` ×2 / `sleep 0` 之后）⇒ `ctx.at` 在 INFOIT 在屏期间
//   任何一拍注册都能命中；消费方 = `alchemy-helper.ts` 的材料跳转状态机（phase 3 / 4 各用一次）。
// ⚠ `sleep 0` ⇒ 这个循环转得**很快**：handler 只在 `jumpPhase` 的两拍里做事，其余拍只 `next()`。
export const INFOIT_SCRIPTLET_JMP_POS = 0x062c;

// `label_000024F4`（视图 `:627`；`pos 0x24F4`）= **页几何 + 热区重排**函数入口：
// 第一条就 `mov (local-int a444) 0`（**切 tab / 进屏都清滚动**），随后按 `a43c[a44c]` 重算
// `a446`（本页行数）/ `a448`（最大首行）/ `a447`（thumb 长）/ `3f6`（thumb y）与 29 项热区
// （含把选中 tab 的命中带拔高）。函数以 `ret` 结束（视图 `:732`）⇒ 可直接 `call`。
// ★ 消费方 = `alchemy-helper.ts` 的材料跳转 phase 3：`edit.local.set(a44c, T)` 之后 `callGuest` 它，
//   让页几何按新 tab 重算（⛔ 不写 `movLocal`：那是单拍 one-shot，几何不会留到下一步）。
export const INFOIT_GEOMETRY_POS = 0x24f4;

// `label_00006580`（视图 `:1302`；`pos 0x6580`）= **右侧总绘**（tab 条 + 列表行 + 计数行 + 详情）函数入口。
// 输入只有 `a44c`（画 tab 条）/ `a444`+`a446`（画行）/ `a44e`（详情）⇒ 换 tab 后重画一次即可。
// ★ 消费方 = `0x1B14`（page-step 例程）在 `:498` 内部 `call` 它；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_TAB_POS = 0x6580;

// `label_00007760`（视图 `:1508`；`pos 0x7760`）= **滚动条**函数入口。
// `a448 == 0`（单页）⇒ 整段直接 `ret`（不画）；否则按 `a447`（thumb 长）/ `3f6`（thumb y，由 `a444` 算）画。
// ★ 消费方 = `0x1B14` 在 `:499` 内部 `call` 它（写 `a444`/`3f6` 之后）；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_SCROLL_POS = 0x7760;

// `label_00007BFC`（视图 `:1553`；`pos 0x7BFC`）= **选中条 / 悬停态 / 详情刷新**函数入口：
// 先把 `b3f6`（已选物品 id）搬进 `a44e`，再判悬停项、必要时 `call 0x2CFC` 重画左面板，
// 并清 `e7852` 的"新着"标（`:1615-1618`）。
// ★ 消费方 = `0x1B14` 在 `:500` 内部 `call` 它；`alchemy-helper.ts` **不直接调**。
export const INFOIT_DRAW_HILITE_POS = 0x7bfc;

// `label_00001b14`（视图 `:467`；`pos 0x1B14`）= INFOIT **自己的 page-step 例程** —— 引擎怎么滚一页，
// 插件就怎么滚一页（⛔ 不要在 JS 里再抄一遍 thumb 公式）。调用形状（调用者 = 滚轮 `:214` / 摇杆 `:452`、`:464`）：
//   ① `7ea`（= `INFOIT_SCROLL_STEP_LOCAL_ID`）放**方向**：`<= 0` ⇒ `+1`、`> 0` ⇒ `−1`（`:475-481` 用 `gr` 取 `7ea > 0`、`jcc` 在条件为 0 时跳到 `7eb = 1` 那支；⚠ 与直觉相反，实测见 `docs/03-emulator/scripts/INFOIT.md` §材料跳转）；
//   ② `call 0x1B14` ⇒ 它把 `a444 += 方向`（夹在 `[0, a448]` 里）、**重算 `3f6`（thumb 顶 y）**、
//      再 `call 0x6580 / 0x7760 / 0x7BFC` 重画三个块，最后 `ret`（`:492-502`）。
// ★ 所以"滚到第 first 行"= `edit.local.set(a444, first−1)` + `edit.local.set(7ea, 0)` + `callGuest 这里`：
//   一行 JS 公式都不抄，`3f6` 由引擎自己算 ⇒ thumb 与列表永远同源。
// ⚠ 单页（`a448 == 0`）/ 拖动中（`a449 >= 0`）它会**提前返回**（`:468-472`）⇒ 单页时不要走这条路
//   （`0x24F4` 那时已经把 `a444 = 0`、`3f6 = 0x7A` 设好了）。
export const INFOIT_SCROLL_STEP_POS = 0x1b14;

// ===========================================================================
// ALCHEMY.BIN（doc: `docs/03-emulator/scripts/ALCHEMY.md`）
// ===========================================================================

// ALCHEMY **主轮询体**尾的 `jmp label_00000d24`（`pos 0xD50`）—— scriptlet POC 的入口点。
// 它每轮轮询都执行（`get-input-type` / `sleep 1` 之后），所以 `ctx.at` 在进屏后任何一拍注册都能命中。
// ⚠ 入口初始化段的 `pos 0x0F0`（`jmp label_00000188`）**不能**用：它是 `jcc (global-int 16dc)`
//   的条件支（16dc==0 走 `0x0FC`，跳过 0x0F0；save17 实测 16dc=0 ⇒ 0x0F0 从不执行）。
// 宿主 scriptlet 的 ops：`movGlobal 0x708001=3` + `callScript 0x51F1`（INFOIT）；
// INFOIT 退出后宿主自动 `jmp` 回本 jmp 的原目标（`label_00000d24`，继续轮询）。
export const ALCHEMY_SCRIPTLET_JMP_POS = 0x0d50;

// ALCHEMY 主轮询体入口 `label_00000d24`（`pos 0xD24`）—— scriptlet 尾条 `jmp` 的**原目标**。
// POC 的最终判据：INFOIT 退出后必须落在 `0xD24`；仅"脚本名还是 ALCHEMY"不够
// （尾条 resume raw 坏了会从 `0x3C` 重跑、脚本名照样是 ALCHEMY ⇒ 假绿）。
export const ALCHEMY_SCRIPTLET_RESUME_POS = 0x0d24;

// ALCHEMY 输入回调的**读点之后第一条指令**（`pos 0xE14`；`ALCHEMY.BIN.txt:204`）。
// ★ 为什么不是 `read-mouse-button` 那一条（`pos 0xE08`）：`lift_instr_hook` 在**指令执行前**
//   触发 ⇒ 在 0xE08 上 `3f1` 还是上一次的值；0xE14 是 `read-mouse-pos`（0xDF4）/
//   `read-mouse-button`（0xE08）之后的第一条 ⇒ 这一拍读到的 `3ed/3ee/3f1` 才是当前值。
// 回调的两条分支（`3fd != 0` 的 `mov 3f1=1` + `jmp` 0xE14，与 `3fd == 0` 的读段）都汇到这里
// ⇒ 一个点覆盖整段输入读；消费方 = `alchemy-helper.ts`（INFO 按钮的边沿检测）。
export const ALCHEMY_INPUT_READ_POS = 0x0e14;

// ALCHEMY.BIN 的 FELLOW 清理块（`label_00002794` 的 `3f7 == 3` 支）里，`sub (local-int 3f7) 0 1`
// 的**下一条**：`call label_0000146c`（重登记 joy / mouse callback）→ 7 个 draw →
// `jmp label_00006058`（`0x6058` = `ret`）。消费方 = `alchemy-helper.ts` 的 INFO ops 第 2 条
// `callGuest`：INFO 返回后**跳过** `sub 3f7 1`（它把当前 tab 减一，是 FELLOW 专用语义），
// 直接走 ALCHEMY 自己的重登记 + 重绘；块尾 `jmp 0x6058` 的 `ret` 弹回 scriptlet 尾条 jmp
//（payload +12 = call 压入的返回位置）。
// ⚠ 任务书写的 `0x2814` 实测是 `call-script 5111`（`sub` 之前一条）；真正的 `call 0x146C` 是
//   `0x283C`（直接读 `dist/install/ALCHEMY.BIN` 的 `0x283C` = `8F 00 00 00 00 00 00 00 0C 05 00 00`，
//   raw 0x50C × 4 + 0x3C = 0x146C）。
// ⚠ `window` 取该 call 起 **8 条**（call + 7 draw）：任务书说的 3 条版在 ALCHEMY.BIN 里命中
//   33 次（`call label_?` 连排不唯一）⇒ 按工具的「窗口不够唯一就加宽」取到 8 条（唯一 1 次）。
export const ALCHEMY_REGISTER_POS = 0x283c;

// ===========================================================================
// MES.BIN（无 doc；读数 = 静态指令网格，见 `MES_MAIN_LOOP_JMP_POS` 的 note）
// ===========================================================================

// **MES.BIN 主轮询体尾的 `jmp`**（@`0x2188`，`jmp label_00002140`）：`get-input-type` / `eq` /
// `jcc` / `sleep 1` 之后**每轮都走**（视图 `:362-367`）。消费方 =
// `routes/scenario-save20-vortex-turns.ts`：MES 消息框在屏时用它当"本屏还在"的采样点
// （替代已删除的 `ctx.at({script:"MES.BIN"})`）。
// ⚠ 这是**每轮一次**的点，不是"每条指令"；重试常数按轮次计（见消费方注释）。
export const MES_MAIN_LOOP_JMP_POS = 0x2188;

// ===========================================================================
// ALLMAP.BIN（doc: `docs/03-emulator/map-units.md`；世界地图 / SELSTAGE 的父帧）
// ===========================================================================

// ALLMAP **主轮询体**尾的 `jmp label_000015a8`（视图 `:349`；`pos 0x1628`）—— scriptlet 镜像的入口点。
// 它每轮轮询都执行（`get-input-type` / 两个 `jcc` / `sleep 1` 之后）⇒ 是「每图驻留」表
// （`14Dxx` / `14DD40..`）逐张装载后判定的唯一可重入点；init 段的 `jmp` 只走一次，⛔ 不能用。
// 消费方 = `routes/scenario-save19-map-unit-query.ts`：`scriptletImage(LOAD_STAGE_PLAN, param=mapNo)`
// 提交 `mov b222` + `call-script SETSTAGE`；下一次同点命中 = 子 SETSTAGE 已返回。
export const ALLMAP_SCRIPTLET_JMP_POS = 0x1628;
