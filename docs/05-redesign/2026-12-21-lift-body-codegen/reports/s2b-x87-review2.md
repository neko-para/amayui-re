# S2b-x87 §22 收口复核（非实现者）

日期：2026-12-21（Asia/Shanghai）。对象：`decisions.md` §22 的修复项；基线 `s2b-x87-review.md`。
**结论：放行（0 阻断）。** 复审提的守卫缺口与报告口径已补齐，原 3 个绿变异均变红，产物未变。

## 核对结果
- **原 3 个绿变异（复跑，均已还原）**
  | 变异 | 结果 | 读数 |
  |---|---|---|
  | `fsubr` 表 `subtract_reversed`→`subtract`（`lower.cpp:491`） | 红 | exit 1，2 failed（`fsubr m32`、`fsubr st,st(1)` 形状） |
  | 算术内存 helper 去 `_int`（`lower.cpp:2933-2934`） | 红 | exit 1，5 failed（fiadd/fisub/fisubr/fidiv/fidivr m32int） |
  | `fld` 宽度检查去掉 `80`（`lower.cpp:2599-2600`） | 红 | exit 1，3 failed（fld m80 auto/形状） |
- **新断言**：`body_emit_guard.cpp:2250-2303` 覆盖 m16int/m64int/m80、非 pop store、算术内存（含 `_int`）与 `fsubr/fdivr/fisubr/fidivr` 反向名；字节编码/期望 helper 名与人读一致，能锁住 helper 名/宽度/反向名。报告 §6 改为“实际断言”，并声明未逐形态（整数算术以 m32int 代表）与不声称全集，口径准确。
- **kSafe 五项**：`lower.cpp:430,438` 已含 `fbld/fbstp/ficom/ficomp/fldl2t`；`fcomi/fucomi/fcomip/fucomip` 仍不在名单。
- **报告**：`s2b-x87-report.md:32-34` 已改“显式枚举、不声称全集”；constant 行只列已实现 6 个；表外清单（`:329-331`）含 `fldl2t` 与四项，准确。
- **产物/范围**：21 件哈希与报告表 21/21 一致；第二跑 `.verify` 21/21 逐字节一致（已删）；16 part `-fsyntax-only` 16/16、stderr 0；`ctest -R '^age-engine-body-emit$'` 1/1 Passed；`decode/ir/validator` 哈希仍=S2a-2，`lower.cpp` 仅新增 kSafe 五项，guard 仅新增断言；未 commit。
- **还原**：`lower.cpp=401fbe94…1598`（=备份 fix2）、`render.cpp=e0714e7d…3614`、`body_emit_guard.cpp=5e3b188a…8da8b0`；重建后 guard all checks passed。

## 剩余
- 无阻断项。守卫故意未覆盖的表内组合（如整数算术 m16int/m64int）仍由 stub 存在与 m32int 代表断言覆盖，且报告已明示，可接受。
- 下一步仍按 §22.5：S2c 间接调用待用户裁决，不启动实现。
