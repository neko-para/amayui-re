# AOT v13 待核 · 回调入口 EA 的运行期判据（非 D-ABI 入口 ⇒ 响亮停）

- id: REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: ruling (a): D-ABI selection stays an explicit build-time input and the runtime entry criterion stays a loud stop. The callback EA is already a census closure root (aot/closure.txt: 0x004B92F0, why=indirect-entry) and is specialised when the selection set includes it (@g_4B92F0_s in .tmp/v13-full/split1/lift_aot.ll); on mac SAVE10 without the union loudly stops naming that EA (sync-call=1 ok=0 stop=1) and with -DLIFT_AOT_PROTO_DABI=0x004B92F0 gives sync-call=42 ok=42 stop=0 (continuation 69). Auto-including indirect-entry roots would touch 2320/3376 roots (mostly intra-function blocks) and blow every specialistion baseline. Reopen if: out-of-box runs become mandatory, >=2 new callback EAs appear in one run, or split=8 + the 20MB cap is fixed.

## 待核（原命题）

回调入口 EA 的可得性：`WndProc` 是 guest 在 `RegisterClass` / `SetWindowLong` 里给的（**运行期**），构建期不可枚举。

## 裁决（2026-12-14 父级，依据只读审计 `.tmp/v13-ks/plan.md` §K3）

**（a）保持"选择集是构建期显式输入" + 运行期响亮停。** 依据：

- **"构建期不可枚举"对闭包不成立**：`aot/closure.txt` 里 `0x004B92F0` 就是 `why: indirect-entry` 的闭包根
  （census 观测补静态枚举）；**D-ABI 选择集 = 全闭包**时它被特化（`.tmp/v13-full/split1/lift_aot.ll` 的 `@g_4B92F0_s`）。
  ⇒ 真正的问题不是"能不能预收进闭包"，而是 **D-ABI 选择集策略**。
- **两档读数合起来就是判据**（2026-12-14 mac，`.tmp/v13-on/report.md`）：
  不带并集跑 SAVE10 ⇒ 第一次 `DispatchMessageA` **响亮停并点名 `0x004B92F0`**（`sync-call=1 ok=0 stop=1`）；
  带并集（`-DLIFT_AOT_PROTO_DABI=0x004B92F0`，P3.5 既有行为、不是新开关）⇒ **`sync-call=42 ok=42 stop=0`**、续延 69。
- **不选 (b)（自动把 `why=indirect-entry` 并进选择集）** 的代价包络：那类根 **2,320/3,376** 且多为**函数内部块**
  （自动并 = 改分量划分）；上包络 = D 体 79→**2,635**、`.ll` 185 MB、split8 part00 109 MB（≫20 MB 且 split8 today 崩）、
  win32 全闭包 split1 编译 278 s ⇒ 既有 `specialized` 基线（24/45/79/80）全部不可比。

**反证条件（任何一条成立 ⇒ 重开并改走 (b)）**：① "开箱即跑"成为硬要求（不许使用者给并集）；
② 单次 run 出现 **≥2 个新回调 EA**（并集变成猜谜）；③ `split=8` 与 20 MB 上界修好后，全闭包成本可接受。

## 未做（诚实边界）

- **发射器的入口判据分支没有纯测试**：`lift_gen_emit.cpp` 里 `@lift_call_guest_sync` 的 `is_dabi` 判据与 `cs_bad` 的
  `@lift_proto_sync_not_dabi` 调用，删掉只有"带输入的 ON 跑"（资产档，不是 CTest）会发现。建议补一条 **生成器形状用例**
  （照 `lift-aot-ir-target-attrs` 的形状：ON 档对 fixture roots 生成支持块，断言 `icmp eq i32 %kind, 0` 与那处 call 存在；
  变异 = 删那一行 ⇒ 红）。C++ 侧已有 `sync-call` CTest 守。
- 自动预收（(b)）的成本没实测（只有包络估计）。
