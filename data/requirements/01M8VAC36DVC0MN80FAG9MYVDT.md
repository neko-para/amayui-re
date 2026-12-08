# AOT 块边界只做 dispatch：删 fireDueTimer / 定时器块 / 宿主事件泵

- id: REQ-01M8VAC36DVC0MN80FAG9MYVDT
- type: req
- status: dropped
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

AOT 块边界只做 dispatch：删 `fireDueTimer`、`pumpSyntheticEas` ②、主循环⑤、`presenter_.pumpHostEvents()` + `next_present_check`；保留 ①（GuestCallStack 续延）/③（SEH），判据 = “guest 引起的控制转移”。

## 判据

- 代码形状：`aot_run.cpp:279` / `:180-201` / `:960-980` / `:828-857` 删除；`timerFires_` / `timer_null_warned_` 删；`kTimerCallbackReturnEa` 迁移后主线程不再识别（响亮停）。
- 守卫：`tools/test/aot-boundary-shape.test.mjs#aot-boundary-shape/no-host-semantics`（token 扫描 + 白名单）。
- 旧 Machine 双轨：`AotHost::prepare()` 断言 `cpu_.winmm == &winmm_`；`run()` 收口断言 `cpu_.shim.timers.empty()`。

## 未做

- 旧协作式路径只服务 Machine 夹具（`timer_ext`），AOT 产品臂不允许走。
- 设计：`docs/03-emulator/winmm/design.md` §3/§5。
