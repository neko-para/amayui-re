# 交叉线程 CS 真阻塞（guest CRITICAL_SECTION 跨两条执行流）

- id: REQ-01M8VAC3VR7ZM3K20ABM86APH9
- type: req
- status: open
- parent: REQ-01M7JHSE82SRRH0QJ7G6GXRD0Y
- tags: [emulator-lift, aot, winmm]

## 一句话

guest `CRITICAL_SECTION` 跨两条执行流真阻塞：`CriticalSectionTable` 已有宿主 `recursive_mutex`；只要求两条执行流 `thread_id` 不同。

## 判据

- winmm 用新 guest thread id；`Enter` / `Leave` 真挡；`releaseAll` 前取令牌（三段式，照 `audio.cpp:1451-1466`）。
- 守卫：`apps/emulator-lift/tests/winmm_cs.cpp#winmm-cs-block/blocks`、`apps/emulator-lift/tests/guest_token.cpp#guest-token-stress`；`violations=0 / max-concurrent<=1`。

## 未做

- 原子性/TSO 未建模（同第二执行流单）；Pause → kill 锁环未取证，只给上界。
- 设计：`.tmp/winmm-thread/design.md` §2.4/§2.7。
