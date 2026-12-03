# winmm 线程化：设计 / 取证 / 复审（入库副本）

> 这些文件 2026-12-02 原本只在 `.tmp/winmm-thread/`（`.tmp` 是本地临时区、不入库、跨机器不可见）。
> 2026-12-03 原样迁入这里，只把文内的 `.tmp/winmm-thread/` 引用前缀改成 `docs/03-emulator/winmm/`。
> 现行设计真源 = **`design.md`（v2）**；其余是它的输入或历史版本。

| 文件 | 是什么 | 什么时候用 |
|---|---|---|
| `design.md` | 设计 v2（1065 行）：`WinmmTimerService` + 第二 `X86` + boundary 拆除 + 消息泵 + UI 闸 + CS + 文档 | 实施剩余 winmm 改动的**唯一设计真源** |
| `report.md` | 真机取证（493 行）：唯一 `timeSetEvent` @ `0x4CFB61`、`TimeProc` @ `0x4D5E40`、one-shot/movie EOS、线程语义证据 | 核 EA / 核"真机怎么做"时 |
| `review-v1.md` | 对 **v1** 设计的复审（P0×7 / P1×13 / P2×7）；v2 逐条修了它 | 想知道 v2 为什么这么改时 |
| `design-v1.md` | v1 设计（627 行），被 v2 取代 | 只为 `review-v1.md` 的行号引用保留 |
| `parts/1.md` … `7.md` | 设计 v2 §8 的 7 个拆单提案（已合并进单 `REQ-01M8VEKNFFZZVD3T683E6Z495D`，**历史，不是当前工单**） | 查某一块的原始判据草案时 |

★ 进度 / 未做 / 已落地：只看
`node tools/requirements.mjs --show REQ-01M8VEKNFFZZVD3T683E6Z495D`（⛔ 不在本目录写状态）。
★ 已落地的"不涉线程两块"口径：`docs/03-emulator/design-notes.md` 的 `L3-host-pump-01` 与
`docs/03-emulator/host-pump.md`；UI 闸代码 `apps/emulator-lift/src/runtime/host_thread_gate.h`。
