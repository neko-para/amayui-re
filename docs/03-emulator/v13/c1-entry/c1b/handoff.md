# C1b-2+3 handoff（停在父级裁决点；未 commit）

- 实现/验证报告：`.tmp/v13-c1b/c1b-2-3-impl.md`
- 日志：`.tmp/v13-c1b/c1b-2-3/`
- 当前 `apps/emulator-lift/out` cache：OFF / split=8 / RelWithDebInfo / NOTE_WRITE=OFF。

## 现状
C1b-2+3 产品代码、表/入口、D 控制流内化、runtime ABI、测试/守卫/夹具已落；目标形状可生成、可 verify IR、
可编译链接。具名测试（entry-model/entry-abi/proto-dabi/emit-edges/closure-imm32/s7-contagion/
ir-target-attrs/gen-host-hook）全绿；源码守卫 24/24 绿；requirements validate 6/6 绿；lift --check 绿。

## 两个待裁决发现
1. 目标 split=8 max-part 41,737,590 B > 30 MiB cap（总 333,704,171 B）；`--verify-split` 红。
   选项：split ≥ 11（建议 12）或 cap ≥ 41,737,590 B（本轮未改）。
2. 目标 boot 命中 `@lift_entry_miss` 非 root 外部入口 0x0050C764（源 D 分量 0x50C71C 的
   `bb_50C735 -> 0x50C764`；目标是非 root entry of 0x50C75F；IR part05.ll:860120-860122）。
   ON/OFF boot 均停 frame 0；SAVE10 未跑。未 promotion / 未加根 / 未扩 U 例外。

## 第一条命令（需要父级先裁决 A/B）
- 若改 split/cap：先按裁决改 CMake/configure，再重跑 ON `--verify-split`、build generated、opt verify 8 份。
- 若保持现状只做准备：`cd apps/emulator-lift && cmake --build out --target emulator-lift-gen --parallel 4`。
