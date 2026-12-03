# 交叉线程 CS 真阻塞（guest CRITICAL_SECTION 跨两条执行流）

- id: REQ-01M8VAC3VR7ZM3K20ABM86APH9
- type: req
- status: dropped
- parent: REQ-01M7JHSE82SRRH0QJ7G6GXRD0Y
- dropped_reason: 合并到 REQ-01M8VEKNFFZZVD3T683E6Z495D：设计 v2 是一个整体改造，7 单散在 5 父下会变成'实现了不关单'；范围/判据/未做都在合并单正文。
- tags: [emulator-lift, aot, winmm]

## 一句话

guest `CRITICAL_SECTION` 跨两条执行流真阻塞：`CriticalSectionTable` 已有宿主 `recursive_mutex`；只要求两条执行流 `thread_id` 不同。

## 判据

- winmm 用新 guest thread id；`Enter` / `Leave` 真挡；`releaseAll` 前取令牌（三段式，照 `audio.cpp:1451-1466`）。
- 守卫：`apps/emulator-lift/tests/winmm_cs.cpp#winmm-cs-block/blocks`、`apps/emulator-lift/tests/guest_token.cpp#guest-token-stress`；`violations=0 / max-concurrent<=1`。

## 未做

- 原子性/TSO 未建模（同第二执行流单）；Pause → kill 锁环未取证，只给上界。
- 设计：`docs/03-emulator/winmm/design.md` §2.4/§2.7。
