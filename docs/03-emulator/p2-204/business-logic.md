# P2 · 业务逻辑 / 引擎文本路径 / key（2026-12-08）

> 这是**已确认的业务口径** + 引擎行为摘要 + 当前 key 逻辑。取证细节在 `204-chain.md` / `cache.md` /
> `font.md` / `key.md`；最终状态见需求单。分析在 2026-12-08 被用户叫停，**下面的“开放问题”未闭环**。

## 1. 业务逻辑（已确认）

- 面板：FIELD 里每个可见的魔物の渦（点位类型 5）一块，贴渦的场景位置、随相机、每批重注册。
- 三行：**名字**（引擎名字池，**只透传**；日文/补丁中文都行，不翻译、不判断语言）·
  `出 <已出> / 上限 <上限>` · `已达上限` / `本回合` / `次: <剩余> 回合`。
- **除名字外，HUD 自己的全部文本 = UTF-8 简体中文**（标签 / 数字 / 分隔符 / 状态）。
- 数字 = **全角 ０-９**（引擎 `0x193` 原生输出）；字体 = **Std / Sarasa SC**（不是 Amayui CN）。
- 字号 / 字重 / 颜色 = HUD 现有字体状态（band 0 写一次）。
- 原 `0x204` / CP932 / 名字 / ADV / UI 行为不变；AOT-only；**逐字形缓存必须保留**；
  走引擎绘制管线；非法 UTF-8 / 非 BMP ⇒ U+FFFD + 一次 warn，不崩。
- 非目标：非 BMP、竖排、其它语言、ADV / 剧情、名字翻译。

## 2. 引擎文本路径（摘要；EA 锚见 `204-chain.md`）

- 派发：VM 循环头 `0x4123F0`；handler 表 `[Engine+0xA509C+op*4]`；handler 自己写指令长度
  `[Engine+0x5D8F4+0x78*cur]`，派发器 `0x41346D..0x413487` 按它推进 pc。
- `0x204` handler `sub_423390` → request `sub_456710` → 默认 rich `sub_471180`（`+0x55C != 0`），
  否则 bitmap `sub_46F2D0`（无缓存）。
- rich：入口 `GetCurrentObject(hdc,6)` 存 `h`（`0x471282..0x471294`）；CP932 解码
  `0x4712A0..0x47135F`；`var_48` 只在 cp ∈ `[0x40,0x9FC]` 置 1；`0x4716B2 cmp var_48,0` 才走
  `0x4716D0/0x4716E0` 的 `SelectObject`；`0x471851` / 出口 `0x471D93` 用 `h` 恢复 DC 字体；
  key 写 6 字节 + 终止符 `0x4712F2`；lookup `0x471564` / insert `0x471873`，表 = `Font+0xD74`。
- Font：`Engine+0x14D30`，大小 `0x3967C`；`+0x43C` 主 HFONT / `+0x444` Rebuild 安全字体 /
  `+0x454` HDC / `+0x4D0` LOGFONT / `+0x3963C`、`+0x39640` 绘制 HFONT / `+0xD74` 缓存。
  `Font::Rebuild`（`sub_459F40`）会 delete 9 个旧 HFONT 再重建（字号/字面变化）。
- 数字：`0x193`（concat 的 int→string）产出 **CP932 全角数字 `82 4F..58`**；stock 字体按 CP932 画，
  所以看起来是全角 ０-９。

## 3. 当前 key 逻辑（不是约束）

- stock key：6 B `[size][weight+1][fontdesc 2B][char 2B]` + NUL；只有 `sub_471180` 体内两处引用；
  `sub_428E00`/`sub_434D00` 按 `strlen` + 长度精确比较，支持任意长度；无外部 key 构造。
- 为共享 `Font+0xD74` 并区分 UTF-8 / CP932：key 挪到 `[ebp-0x34]`（32 B 死区，9 条等长 `disp8`），
  变成 7 B（6 字段 + `0x01` marker）+ NUL，靠长度与 stock 6 B key 永不相等；消费者不改。
- 未采用的等价做法：不挪 key，只把 `0x4712F2` 的立即数改 1（marker），shim 写 `[ebp-0x5D]=0`。

## 4. 开放问题（分析被叫停，未闭环）

1. 数字在 UTF-8 路径里的**正确修改层**：改 `0x193` 的数字转换（让它对 fork 输出 UTF-8）还是
   在解码端兼容 CP932 全角数字？当前实现是后者（`82 4F..58` → U+FF10..19）。
2. key 的 32 B 死区没有运行期守卫；未来代码改动可能静默覆盖 key。是否有更简单/有守卫的 key 层。
3. Std face + `code_page=65001` 落在 guest Font / HFONT / DC / 宿主字体模型的哪一层最合适
   （当前：宿主派生 HFONT desc，`charset=134` + `code_page=65001`，2 个槽 + `var_48=1` per-char 选择）。
4. 独立分析（engine-flow / code-plan）与独立审核未完成。
