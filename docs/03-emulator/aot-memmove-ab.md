# SAVE23 A/B · `_memcpy → llvm.memmove` 前后（2026-12-09）

> 口径：**同机、同构建类型、同命令、6 对交替**；不复用历史日志单点。读数只作归因，不是 test 断言。
> 平台 macOS 26.3.1 arm64（M3 Pro）· RelWithDebInfo · Ninja · `LIFT_INSTRUMENT=ON`。

## 0 为什么要重做基线

16:07 的历史基线（大尖峰 1247.376 ms）之后，树里又落了 `--age-profile` 与 `_memcpy → llvm.memmove`。
单点历史读数既不能隔离改动，也受当次负载 / 热状态影响。⇒ 从两个提交**各自重建二进制**，交替跑。

| 臂 | commit | 说明 |
|---|---|---|
| base | `0316da99` | memmove 之前（gate/do 仍在） |
| new | `619a8613` | 当前 HEAD（单元根直接 `llvm.memmove`） |

## 1 怎么复现

```bash
# 两个臂各自构建（同一 out 树；切提交前先 git stash / 工作树干净）
git -C <repo> switch --detach 0316da99
cd apps/emulator-lift && cmake --build --preset macos-arm64
# 保存 out/amayui-cli + out/libamayui-core.dylib；把 amayui-cli 的 @rpath 改成 @loader_path
git -C <repo> switch main && cmake --build --preset macos-arm64   # new 臂同样保存

# 每次 run 从同一份 pristine appdata 复制；命令与 SAVE23 路由一致：
#   --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info
#   --profile --profile-slow-frames 32 --plugin-profile --no-clipboard
#   --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud
# 6 对顺序平衡：pair 1–3 = base→new；pair 4–6 = new→base。
```

每 run 13–14 s；exit 0，`stop : plugin-exit` 在。帧读数取 `slow-frame` 的 `wall_ms / insns / shim_ms`（`frame-ms` 的累计 insns 行偶被其它线程日志截断）。

## 2 读数：点击响应大尖峰（insns ≈ 2.157–2.159 B）

| pair | base wall_ms | new wall_ms | Δwall |
|---:|---:|---:|---:|
| 1 | 1347.631 | 1177.780 | −12.60% |
| 2 | 1175.154 | 1063.408 | −9.51% |
| 3 | 1209.975 | 1037.265 | −14.27% |
| 4 | 1187.198 | 1073.600 | −9.57% |
| 5 | 1296.558 | 1115.448 | −13.97% |
| 6 | 1313.406 | 1137.989 | −13.36% |
| **中位** | **1253.266** | **1094.524** | **−12.67%** |

- **6/6 对同向为负**；`insns` 中位 2,159,092,748 → 2,157,204,504（−0.087%）。
- 第二尖峰（insns ≈ 203.0 M）中位 178.478 → 163.515 ms（−8.38%），但 4/6 同向、pair 6 有 +31% 离群 ⇒ 弱证据。
- ≈84.7 M 桶中位 104.974 → 96.310 ms（−8.25%，5 对）；≈97.2 M 桶中位 108.582 → 107.810 ms（−0.71%，不显著）。

## 3 与历史单点的关系

- 16:07 历史大尖峰 **1247.376 ms** ≈ 本次新构建 base 中位 **1253.266 ms** ⇒ 大尖峰的历史读数**没有明显负载污染**。
- 20:22 当前读数 **1067.994 ms** 落在 new 臂 1037–1178 区间内 ⇒ 与 new 中位一致。
- 同一臂内大尖峰仍 1037–1348 ms（约 ±12%）、第二尖峰 156–239 ms ⇒ **单点不能当 A/B 结论**；历史帧 214 的 367.9→92.9 ms 没有被复现为同桶尖峰，按一次性 stall 处理。
- ⇒ 后续收益判断一律用**同机交替 A/B**；⛔ 不拿历史日志单点比较。

## 4 产物（`.tmp/` 是 gitignored 的本轮现场）

- 二进制 + manifest：`.tmp/ab/base/`、`.tmp/ab/new/`
- IR 快照：`.tmp/ab/base/ir/`、`.tmp/ab/new/ir/`（base 有 gate/do、`memmove=0`；new 反之）
- 日志：`.tmp/ab/runs/{base,new}-{1..6}/run.log`
- 完整表与解析脚本：`.tmp/ab/report.md`、`parse.py`、`summarize.py`

## 5 限制

- `--profile` 有插桩税，但两臂相同；`--age-profile` 未开。
- 墙钟受单机热状态 / 调度影响；<5% 的差异不应当作通过条件（本次 12.67% 高于该门）。
