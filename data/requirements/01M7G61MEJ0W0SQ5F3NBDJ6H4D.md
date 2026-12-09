# AOT 臂：EnumSystemLocalesA 回调续延桩写的是字面量 0x7FFEF000（桩页外）⇒ 「加载存档」响亮停

- id: REQ-01M7G61MEJ0W0SQ5F3NBDJ6H4D
- type: bug
- status: done
- parent: REQ-01M7CD1NRK9P5WKR5PJ6GW3067
- repro: docs/03-emulator/defects.md#BUG-25
- severity: S2
- done_reason: 原 enum 回调 case 随解释器退役删除（P0b 2C-B）；EnumSystemLocalesA 的宿主参数面仍由 locale-ext/enum-locales-bad-args 守，guest 回调「无缓存」面不再有等价守卫。
- tags: [emulator-lift, aot, shim]

## 复现

（待写：怎么观测到这个分歧，越短越好）

## 期望 / 实际

（待写）

## 影响

（待写）
