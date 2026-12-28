# 2026-12-28 · `sub_4DA000` 分析与统一 ESP/EBP 栈寻址（分析 / 设计 / 复审归档）

> 归档：2026-12-28。本目录文档从 `.tmp/manual-4da000/` 移入仓库，以便换设备后续接。
> 证据/设计基线：main `72ea8fd8`（分析、设计原稿）；设计复审基线 `cc3b192d`；实现与复核基线 `3599b345 → c14d2f7c`（提交 `415922db`、`9bca747d`、`4c73e60b`、`c14d2f7c`）。本轮未 push。

## 文档

| 想知道什么 | 看哪份 |
|---|---|
| `sub_4DA000` 的 11 个 manual spot 是什么、为什么是局部数组索引误判、影响面与读数 | [`analysis.md`](analysis.md) |
| 统一 ESP/EBP 帧寻址模型设计原稿（`StackRelation` / `StackAccess` / 发射统一） | [`design.md`](design.md) |
| 独立设计复审：原稿的阻断级事实/边界错误、收敛到 Stage A+B+有限 C 的裁决依据 | [`design-review.md`](design-review.md) |
| 变更复审（三轮）：实现检查、生成物对比、守卫与变异实测、最终放行 | [`impl-review.md`](impl-review.md) |

## 父级裁决与最终边界（摘要）

- 用户口径：ESP-based 与 EBP-based 参数/局部引用都是维护计算出来的地址；不一致时应重构使之一致，**不按寄存器身份退化、不按 `fstp [esp+disp]` 形状特判**。
- 实施以 `design-review.md` 的收敛边界为准：Stage A（StandardEbp 关系分析）+ Stage B（共享 resolver、ESP/EBP 同坐标）+ 有限 Stage C（frame image+dyn alloca 单存储/anchor）；`StandardEbp && !fuzzy_sp_aligned` 专属。
- 未做/保留：Stage3（pending 全坐标化、EspSlot 坐标/D/materialize）、Stage4（frameless/dynamic bounds）、间接调用 `stack_args`/ABI；S2（check/emit pending 门差异）为已知残余，代码注释与复审记录已注明。
- 实现结果（default 模式，before→after）：`0x004DA000` 11→0 `emitted_auto`；`0x004E70FD` 1→0 `emitted_auto`；`0x0050C87B`、`0x004B06D0` 相对改前基线仍 manual；`auto→non-auto=0`。当前读数见 `CTX.md` §2。

## 怎么复现 / 怎么查

```powershell
cd E:\Projects\amayui-re
# 具名测试（改动面）
ctest --test-dir apps/age-engine/out -R "^(age-engine-body-emit|age-engine-body-abi|age-engine-group-corpus|age-engine-runtime-l0)$" --output-on-failure
# 重生成（默认 frozen 输入；输出默认 apps/age-engine/generated，gitignored）
bash apps/age-engine/scripts/regenerate.sh
# 或直接调用 driver（参数顺序见 apps/age-engine/scripts/regenerate.sh）
apps/age-engine/out/bin/age_engine_body_emit_gen.exe `
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE `
  apps/age-engine/abi/groups.tsv `
  .tmp/stack-anchors-out `
  apps/age-engine/abi/manual-overrides.tsv `
  apps/age-engine/abi/group-ranges.tsv `
  apps/age-engine/abi/indirect-overrides.tsv `
  apps/age-engine/abi/import-contracts.tsv `
  apps/age-engine/shim/generated/manifest.tsv `
  apps/age-engine/abi/host-overrides.tsv
# optimistic 模式：上述命令末尾追加 --optimistic-indirect-pending
```

- 生成物对比快照（`.tmp/esp-impl-out/{before,after}`、`.tmp/ctx-opt-out`）是本地 scratch，**未入库**；需要时按上面命令重生成即可复算。
- 分析/设计/复审中的 EA 是锚；`lower.cpp`/`.lst` 行号只是定位。
