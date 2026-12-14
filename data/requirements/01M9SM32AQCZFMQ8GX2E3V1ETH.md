# 🐞S3 生成 IR 里 6 个 ret i32 <常量> 不在派发表；--verify-split 判据 5 只看 bb_exit_ 标签（扫不到）

- id: REQ-01M9SM32AQCZFMQ8GX2E3V1ETH
- type: bug
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- repro: apps/emulator-lift/src/gen/lift_gen.cpp#bb_exit_
- severity: S3
- tags: [emulator-lift, aot, gate]

## 事实（2026-12-14 只读审计，`.tmp/ea419261/plan.md`）

生成 IR 里有 **6 个 `ret i32 <常量>` 的常量不在派发表**：
`0x418C93` / `0x418E00` / `0x41B974` / `0x434702` / `0x441DB6` / `0x4C777A`
（逐个核过 `out/aot/lift_table.inc` 的 `LIFT_AOT_ENTRY` = **0 命中**）。它们**全部**跟在
`call __CxxThrowException@8` 后面 —— 那一调用**不返回** ⇒ 今天**不可达、不炸**。

`--verify-split` 判据 5（`src/gen/lift_gen.cpp`，扫 `bb_exit_<EA>` 标签）**只扫那一类标签**
⇒ 这类"内联常量返回"在判定面之外。

## 为什么算缺陷（静态判据的覆盖面被静默缩小）

判据 5 的意图 = **"生成物里每个被当成 EA 的常量都必须能在派发表里解析"**。这 6 个常量绕过了它，
而且它们的形状（`ret` 一个派发表里没有的 EA）与 `0x00419261` 那类停点是**同一类**
（"EA 不在表里"）——一旦其中某个真的变成可达（例如 `__CxxThrowException` 的行为变了、或异常路径回来），
就会以 `decode-error` 的形式出现，而**没有一条静态判据预先盯着它**。

## 修法候选（二选一，⛔ 不要两个都做）

1. **扩判据 5**：在 `--verify-split` 里也扫 `ret i32 <常量>`（排除 `-1/-2` 一类哨兵），表里没有 ⇒ 点名；
2. **改生成器**：这些出口本来就在"不会返回"的调用之后 ⇒ 发 `unreachable`（或让已死块不发射），
   产物里不再出现这些常量。

倾向 1（判据面更宽，且不动生成物的可读性）；2 更根治但会改产物（要重跑指纹）。

## 判据

`--verify-split` 在该输入上**点名这 6 个**（或生成物不再出现它们），且 26/50/105 根指纹不变。

## 未做

- 没有实现（本轮只读）。
- 没有查这 6 个常量在 `-O2` 后是否被 DCE（判据面与产物面是两件事）。
