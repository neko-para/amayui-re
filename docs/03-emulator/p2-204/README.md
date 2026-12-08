# P2 · 0x204 文本路径取证（归档）

> ★ 这些是 2026-12-08 的**取证 / 当时方案**，不是最终裁决。最终业务口径与当前状态见
> `data/requirements/01M98EPG7NBC2Q4JPKFHKSC2WB.md`；实现以当前代码 + `docs/03-emulator/aot-fork.md` 为准。
> ⚠ 其中 `font.md` 的 v1 换算错误已在文内订正；`font.md` §4 的 memcpy 方案、`cache.md` 的私有表建议
> 是**当时方案**，后来被推翻（最终：共享 stock Font + per-char 字体选择 + 7 B key）。

| 文件 | 是什么 |
|---|---|
| `204-chain.md` | `0x204` 链 / 解码区 / callsite / `region` 的取证（EA 锚） |
| `cache.md` | 字形缓存 query/insert 是否自包含（`+0xD74` / Hashtable / key） |
| `font.md` | `Font` 对象布局 / `Rebuild` / HFONT / DC / 度量 |
| `key.md` | key 栈缓冲的穷尽引用 / 32 B 死区 / `disp8` 方案 |
| `save22.md` | SAVE22 第 8 回合到上限的只读验证（含场景槽号写死 20 的偏差） |
| `business-logic.md` | 业务逻辑（已确认）+ 引擎文本路径摘要 + 当前 key 逻辑 + 开放问题 |

**怎么查**：EA → `pnpm tools disasm-at describe <EA>`（或 `--bytes`）；语料 =
`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（sha256 前缀 `7a7ba237…`）。
**怎么复现**：`save22.md` 有 SAVE22 的命令；HUD 窗口档命令见该文件与需求单。
