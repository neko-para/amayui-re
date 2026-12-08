# 诊断 / 文档口径随第二 guest 执行流同步（--trace-shims 互斥、SCOPE、contracts、README §2.5、external-docs #8）

- id: REQ-01M8VAC42MK16EWDP3Z8Q3MN7B
- type: req
- status: dropped
- parent: REQ-01M7JHSFB2SSBBNSJ82YDED8M1
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

第二 guest 执行流落地后，文档/诊断口径同步：`--trace-shims` 与 winmm 线程互斥；SCOPE / contracts / README §2.5 / external-docs / audio-implementation 等 16 行清单。

## 判据

- `--trace-shims` 与第二 guest 线程互斥（winmm 启动 + trace 开 ⇒ 响亮停）。
- 文档清单逐条落地；README 不写状态；SCOPE 口径与实现一致。
- 守卫：文档守卫（`layering` / `docs`）+ `--trace-shims` 用例。

## 未做

- 只列清单，不改产品代码；读数进 `docs/03-emulator`。
- 设计：`docs/03-emulator/winmm/design.md` §10。
