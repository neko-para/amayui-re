# 2026-12-28 · age-engine SEH/EH 识别方案（盘点 + 设计）

> 归档：2026-12-28。盘点/设计期间未改代码/数据；本次只落档 `docs`。  
> 证据快照基线：main `a1fef4a9`（生成物 `apps/age-engine/generated/` 本地快照，2026-12-28 01:27）。落档时 main HEAD 为 `72ea8fd8`（`fix(age-engine): define static 8/16-bit shift flags in body emitter`）；本目录**未**针对该提交重新生成/复核读数。  
> 父级裁决（2026-12-28，定稿）：见 [`design.md` §0](design.md#0-父级裁决2026-12-28定稿不再改口径)。本目录其余内容与 §0 冲突时以 §0 为准。

## 文档

| 想知道什么 | 看哪份 |
|---|---|
| 当前 SEH/EH manual 负担有多少、按函数/EA 的清单、reason 分布、与非 SEH 函数如何区分、命令与读数 | [`survey.md`](survey.md) |
| 识别方案：`abi/eh-runtime.tsv` + `EmitStatus::NotGenerated`、host override vs not_generated、thunk 边界、正常路径解析、验收判据、父级裁决 | [`design.md`](design.md) |

## 口径（不重复正文）

- **读数只对快照成立**：`survey.md` 的所有数字锚定 `a1fef4a9` 时的 `generated/`（本地 gitignored 产物）；命令与日期见该文 §1.2。生成物变动后应重新取证，不把本目录的数字当活状态。
- **锚点**：结论锚 PE 字节 / 生成物 EA（或具名 guard）；`.lst` 只用于符号、thunk 属性、chunk 归属注释。大量 EH 运行时函数在 `.lst` 里是 `COLLAPSED`，不能提供指令级证据（详见 `survey.md` 开头与 §5）。
- **不是所有含 EH 痕迹的函数都是 EH 运行时**：普通函数（含 EH prolog/epilog/funclet）不得整体归类为 EH 运行时；`survey.md` §2.5 与 §3.5 给出现状反证。
- **裁决不应被本轮文档重新讨论**：`design.md` §0 是父级 2026-12-28 定稿；其余 `[待核]` / 后续项保留在 §7。

## 怎么查（当前快照的入口）

```powershell
cd E:\Projects\amayui-re
git rev-parse --short HEAD                                    # 证据快照：a1fef4a9；落档时 HEAD 可能已前进
(Get-Content apps/age-engine/generated/manifest.tsv).Count   # 5,551 -> 5,550 data rows（快照口径）
(Get-Content apps/age-engine/generated/manual.tsv).Count     # 583  -> 582 data rows（快照口径）
rg -c "crt_eh_runtime" apps/age-engine/abi/host-overrides.tsv # 10（P0）
```

- `survey.md` §1.1 有 52 个 EA 的显式分类；§2 有逐函数/逐 reason 表；§3 有 EA 级机制证据；§4 有 thunk 形态与可证伪信号。
- 生成/复核：`apps/age-engine/scripts/regenerate.sh` 的输出路径与输入见 `docs/05-redesign/2026-12-21-lift-body-codegen/` 与 `apps/age-engine/abi/README.md`；本目录未执行重新生成。
