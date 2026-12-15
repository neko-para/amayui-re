# U2 change review · font `EnumFontFamiliesExA` synchronous producer

- Date: 2026-12-16 (win32)
- Reviewer: independent change-review subagent (`u2-change-review`); **not** the implementer
- 入库后记（2026-12-16）：复审通过后实现已提交为 `cc196e82`；上文 HEAD / 未提交状态是复审当时的状态。
- Objects: `.tmp/v13-u2/impl/report.md`, `.tmp/v13-u2/design.md`, `.tmp/v13-u2/design-review.md`,
  `git -C E:\Projects\amayui-re-dev diff` and the changed files
- Trees: main `E:\Projects\amayui-re` and dev `E:\Projects\amayui-re-dev` both at HEAD
  `c99a747e868e8fff19484b415fbebc1f112802db`; dev has only the 4 expected uncommitted files
- Logs / backups: `E:\Projects\amayui-re\.tmp\v13-u2\change-review\`
- No product code was kept edited, no commit/stage/merge/reset, no tracked file other than this
  review was written. Mutations below were temporary and restored byte-for-byte (sha256 checked).

## Verdict

**ACCEPT — no blocking fixes.** No hard contradiction with the parent decisions. One ordering
delta relative to the old code (the `cpu.calls`/heap abort moved after `gdiTextMetrics`) is
acceptable and is what design-review must-fix 7's prescribed order (entry checks → sentinel →
fallback-only abort) requires; details in §1.2. Residuals are coverage/log-based-evidence notes
in §10, not defects found in this change.

---

## 1. Producer path (`apps/emulator-lift/src/win32-shim/gdi32_font.cpp`, dev)

### 1.1 Order and structure (verified against file:line)

- New includes: `aot/lift_abi.h` (`:35`), `core/seh.h` (`:40`); `<cstdio>` already present
  (`:31`), `HostStopKind` comes from already-included `core/x86.h` (`:41`).
- Entry checks, in order: `requireDc` (`:551`), `hostThreadGate` (`:552-555`),
  `requireFonts` (`:556`), `proc == 0` (`:557-561`), `gdiTextMetrics` (`:562-567`).
  All of the old early returns are preserved in the same relative order.
- Sentinel probe: `guestSyncAvailable()` / `guestSyncSentinel(cpu, &sync_why)` (`:571-574`);
  this is **after** all early returns (no runtime-shim registration on invalid DC / missing
  fonts / `proc == 0`) and **before** the `cpu.calls == nullptr` split.
- Split check: `if (sentinel == 0 && cpu.calls == nullptr) shimAbort(...)` (`:575-577`);
  heap null / not-ready still hard-aborts unconditionally (`:578-580`).
- Allocation and name preparation unchanged (`:581-627`), `writeTextMetricA` +
  `writeEnumLogFont(..., 0)` (`:628-629`).
- Sync loop at `:631-719`, after the first LOGFONT write and before the old `X86* cp` /
  `cont` (`:721-787`). Every sync exit returns (`:651, :659, :665, :672, :689, :703, :715`);
  the only way out of the loop without a return is the next-iteration path (`:717`).
- Old fallback (`sentinel == 0`) starts at `:721` and is intact (§3).

### 1.2 `gdiTextMetrics` vs the old abort order — determination

Old code aborted on `cpu.calls == nullptr || cpu.heap == nullptr || !cpu.heap->ready()`
**before** `gdiTextMetrics` (old lines 554-556 then 557-562). New code runs `gdiTextMetrics`
first and aborts after the sentinel/split checks.

**This is acceptable, not a must-fix.** Rationale:

- Design-review must-fix 7 prescribes exactly: preserve the entry checks
  (`requireDc` / `hostThreadGate` / `requireFonts` / `proc==0` / `gdiTextMetrics`) →
  compute sentinel (not on invalid calls) → `sentinel==0 && cpu.calls==nullptr` abort →
  alloc/prepare → write first LOGFONT → sync loop / old path. The implementation matches
  that order (`:551-580` before `:581-629`, syncloop `:631`).
- `gdiTextMetrics` is host-only (`src/host/font.cpp:1343-1377`): it reads the host font engine
  metrics / face and fills a local `HostTextMetrics`; it does not write guest memory/CPU
  state. So the only behavioral delta is on an already-invalid state: **fallback path
  (`sentinel == 0`) with missing `cpu.calls`/heap AND a failing `gdiTextMetrics`** — old code
  aborted, new code returns 0 via the "没有可用的宿主字体" branch. No valid/ON product path
  is affected (real runs have fonts, and boot-240/SAVE10 hit the valid path). The old combined
  abort message still fires whenever `gdiTextMetrics` succeeds, which is the normal
  unassembled-fixture case.
- Fully preserving the old abort-before-metrics precedence would require probing the sentinel
  before `gdiTextMetrics` (to split `cpu.calls==nullptr`) or probing before the metrics
  failure check, which is the gratuitous-sentinel case design-review explicitly wanted to
  avoid. No fix required for U2; record it as a known micro-delta if strict legacy abort
  precedence ever becomes a contract.

### 1.3 No sentinel fallback after acquisition

After `sentinel != 0`, all outcomes return; `Unavailable` returns at `:689` with a loud Trap,
so it cannot fall through to the old `call.take_control = true` (`:773`). Verified by reading
the full block and by the post-sentinel adversarial test (`sync_call.cpp:1020-1048`).

---

## 2. Outcome handling (verified)

`GuestSyncKind` has exactly 6 values (`src/aot/lift_abi.h:571-580`); all are handled in the
new switch (no `default`), with `Normal` also covering the defensive `!cpu.running` rule.

| Outcome | Code | Verified behavior |
|---|---|---|
| `Normal` + `r.eax == 0` | `gdi32_font.cpp:693-704` | API **Normal** return 0; logs stop; frees `lf_ea`/`tm_ea` once (`:697-700`); `call.result=0`, `take_control=false`; not sync Stop |
| `Normal` + `r.eax != 0`, last name | `:705-716` | logs completion; frees both; `call.result = r.eax` (last EAX, `:713`); `take_control=false` |
| `Normal` + more names | `:717` | overwrites shared LOGFONT and loops (shared buffers) |
| `Normal` && `!cpu.running` | `:644-653` | defensive stop: `result=0`, `take_control=false`, returns; **no free**; `invokePrepared` turns `!cpu.running` into Stop |
| `Stop` | `:654-659` | `result=0`, `take_control=false`; no eip write (invokePrepared pops shim args / writes ret); **no free, no continue** |
| `Seh` | `:660-665` | `take_control=true`, `cpu.eip = kSehDispatchEa`, `result=0`; no free, no continue |
| `Redirect` / `Bail` | `:666-672` | `take_control=true`, `cpu.eip = r.next`, `result=0`; no free, no continue |
| `Unavailable` (post-sentinel) | `:673-690` | `cpu.running=false`, `stop_kind=Trap`, `stop_why` in a `static thread_local char[256]` (`:680-685`), `result=0`, `take_control=false`, stderr `[sync-call] ⛔` (`:688`), return; **no fallback, no free** |

- Callback signature/args are correct: `{lf_ea, tm_ea, 4u, lparam}`, `argc=4`
  (`:640-642`); `4u` is TRUETYPE_FONTTYPE; not the shim's own 5 args.
- `call.popped_bytes` is not written anywhere in the function (grep confirms only comments
  mention it at `:639`); no `cleanup` is passed to `callGuestSync`; `ctx->cleanup` is only
  used by the old `calls->start` (`:759`, `:777`).
- Stop/Seh/Redirect/Bail/Unavailable and `Normal && !cpu.running` all route through
  early `return`s before the old path.
- The `pushSyncFrame`-failure wording in `lift_abi.cpp` ("本段保持旧路") is explicitly
  counter-noted at `gdi32_font.cpp:676-677`; the producer still loud-stops as required.

---

## 3. Old fallback intact

- `X86* cp`, `cont` lambda (EAX polarity, free on 0 / completion / failed next `start`),
  `call.take_control = true`, `calls->start(..., ctx->cleanup, ..., [cont, ctx]...)`,
  failed-first-start abort and start log are unchanged at `gdi32_font.cpp:721-787`.
- The old path is reachable only when `sentinel == 0`: `guestSyncAvailable()==false`
  (OFF/weak stub) or `guestSyncSentinel()` returns 0 (no stub page / registry). The old
  `cpu.calls==nullptr` abort is preserved for exactly that case (`:575-577`);
  `cpu.heap` abort preserved (`:578-580`).
- No changes to `callGuestSync` ABI, `core/guest_call.*`, `core/shims.*`, `user32_window.cpp`,
  roots/closure/selection, `shimShellMigrated` logic or `kTakeControlImports`.
  `git diff --name-only` lists only the 4 expected files; diff of forbidden paths is 0 lines.

---

## 4. Comment-only changes

- `src/gen/lift_iat.h`: diff is comments only (`:162-167`, `:333-339`). `shimShellMigrated`
  return statements and `kTakeControlImports` are untouched. The new text states the normal
  font path is synchronous, the old `GuestCallStack` path is fallback, and the slot remains
  out of the shell list because the only call site `0x45F6C0` is still U body.
  Minor wording nit (non-blocking): `:164` says "`0x45F6C0` 的 D 体还有未入壳的 GDI 槽
  （调用方仍在 U 体）"; it is clear from "调用方仍在 U 体" that the function is not currently a
  D body, but "的 D 体" is slightly awkward. Not a contradiction.
- `tests/gdi.cpp:24-27`: truthful — this file still covers the old `GuestCallStack` path
  under OFF/weak seam; the normal sync path is covered by `tests/sync_call.cpp`.
- `gdi32_font.cpp` mechanism/state/cleanup comments (`:462-473`, `:504-510`, `:631-632`,
  `:721`) describe sync main path + old fallback correctly. The caller-ECX note is truthful:
  spot-checked the `.lst` at main `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` —
  call return at `150332` (`0x45F767 call EnumFontFamiliesExA`) is followed immediately by
  `150333 .text:0045F76D mov ecx, [ebp+arg_4]`; the callback prologue
  `149005-149030` (`0x45EAC0` onward) uses EBP/EAX/ESP and pushes EBX/ESI but does not read
  ECX before its first use as a return value. Current path is unobservable as noted.
- Stale-claim grep in dev `src/`/`tests/`: only the remaining other producers
  (`EnumSystemLocalesA` / `RaiseException` / `RtlUnwind`) are still described as "还没迁同步";
  no stale "EnumFontFamiliesExA is the only/ must be GuestCallStack" claim remains.

---

## 5. Tests (`apps/emulator-lift/tests/sync_call.cpp`)

Fake-seam additions:

- `s_seq_eax`, `s_seq_stop_at`, `s_last_fake_eax`, `s_first_args` (`:76-81`).
- First-call args captured at `:94-96` (after `s_calls` increment at `:90`).
- Per-call EAX only when `s_seq_eax`: `0x100 + s_calls`, or 0 once `s_calls >=
  s_seq_stop_at` (`:111-117`); existing WndProc cases leave `s_seq_eax=false` (reset in
  `arm` `:169-175` and `beginFake` `:419-425`), so existing behavior is unchanged.
- `setupFont` (`:908-922`): `setupSync` + `initHeap` + `syntheticForTest(true)` +
  `registerGdiFontShims` + `CreateICA("DISPLAY")` + filter LOGFONT with charset 0x80.
  Deliberately no `initSurfaces` (not needed), as design-review suggested.

Four new cases (registered in `main` at `:1070-1073`):

1. `sync-call/font-enum-complete` (`:924-959`): fake returns a different non-zero EAX per
   call; asserts owner-loop `s_calls > 1` (`:947`), callee = passed proc, `argc=4`,
   `args[2]=4`, `args[3]=lparam`, first/last shared lf/tm addresses stable, `Normal`,
   `cleanup=24`, `eip=ret_ea`, `esp=entry+24`, `eax = s_last_fake_eax` (`:957`), heap back
   to baseline (`:958`). This catches returning first EAX or wrong polarity.
2. `sync-call/font-enum-stop` (`:962-989`): first callback EAX=0; asserts `Normal` (not
   sync Stop), `cleanup=24`, `eip=ret_ea`, `esp=entry+24`, `s_calls==1`, `eax==0`,
   heap back to baseline. Catches treating EAX=0 as a sync Stop or failing to free.
3. `sync-call/font-enum-sync-stop` (`:993-1017`): status 1 + `running=false`
   (fake `s_stop_on_call`, `:101-105` sets `running=false`/Trap/stop_why); asserts Stop,
   `next=0`, `cleanup=24`, `!running`, `stop_kind=Trap`, `eax=0`, `eip=ret_ea`,
   `esp=entry+24`, `s_calls==1`; intentionally does not assert heap retention.
4. `sync-call/font-enum-post-sentinel-unavailable-loud` (`:1020-1048`): normal fixture then
   `cpu.calls=nullptr`; asserts `Stop`, `!running`, `stop_kind=Trap`, `stop_why` contains
   `Unavailable` and `EnumFontFamiliesExA`, `s_calls==0` (never reached fake), `eax=0`,
   `eip=ret_ea`, `esp=entry+24`, `guest_calls_.depth()==0` (old frames never started).

Do they truly exercise the new producer and can they fail on old code? Yes:
the fixture establishes a strong seam (`lift_call_guest_sync_present()==1`) and a real
sentinel; the assertions on `s_calls`, `Normal`/`Stop`, `cleanup`, `eip/esp`, and last EAX
require the new loop. The old producer ignores the seam, goes through `cpu.calls->start`
and (for complete/stop/sync-stop) yields Redirect/`take_control=true` with `s_calls==0`;
for the Unavailable case old code hit the entry `cpu.calls==nullptr` abort. The report's
red log records failures of that expected kind (not re-run here; mutation proofs in §7
independently prove the assertions are live).

Coverage gaps (recorded, not blockers): the defensive `Normal && !cpu.running` branch has
no dedicated test; no strong-seam-but-sentinel==0 fallback test (no-bind fixture);
font-specific `Seh`/`Redirect`/`Bail` combinations are not separately tested (shared outcome
mapping is covered by WndProc cases); `Unavailable` is only exercised via `cpu.calls=nullptr`,
not the `pushSyncFrame` failure subcase; the "non-Normal does not free" tradeoff is
intentionally not asserted.

---

## 6. Independent test execution

Commands (dev `out` cache was OFF / split=8 before and after; verified from
`out/CMakeCache.txt`):

- `cmake --build E:\Projects\amayui-re-dev\apps\emulator-lift\out --target lift-sync-call lift-gdi`
  → exit 0. (Ninja printed "premature end of file; recovering" and rebuilt the dependency
  target graph, but only these two targets — no full suite, no ON/CLI build.)
- `ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out -R '^(sync-call|gdi)$'
  --output-on-failure` → **2/2 Passed**: `sync-call` (Test #24) and `gdi` (Test #77).
- Direct `out\tests\lift-sync-call.exe` → **`lift-sync-call: 322 checks, 0 failures`**, exit 0.
  (Expected loud-stop stderr lines from the negative cases are present; no unexpected abort.)

Logs:
- `baseline-build-sync-call-gdi.log`
- `baseline-ctest-sync-call-gdi.log`
- `baseline-sync-call-direct.log`

---

## 7. Mutation proofs (independent; restored exact original bytes)

Only `apps/emulator-lift/src/win32-shim/gdi32_font.cpp` was temporarily mutated. Original
sha256 saved in `gdi32_font.cpp.orig`:
`A34C3DF7FAE1FB25B03CF3BE9A2B27EB1F93B8AEB4DC99FC7BAF3F030D84101D`.
For each mutation: build only `lift-sync-call`, run the full `lift-sync-call.exe` (the CTest
target's binary), capture red, restore from the backup, verify sha256, rebuild
`lift-sync-call`, confirm green. No `callGuestSync` / runtime / other producer / test file
was mutated.

### Mutation A — Normal EAX polarity

- Mutation: sync loop `if (r.eax == 0)` (`gdi32_font.cpp:693`) → `if (r.eax != 0)`
  (treats non-zero as stop; wrong API/loop semantics).
- Build log: `mutA-build.log` (exit 0).
- Red: `mutA-run.log` → `lift-sync-call: 322 checks, 3 failures`, exit 1:
  - `sync-call/font-enum-complete`, `sync_call.cpp:947`: `s_calls > 1u` failed;
  - same case, `sync_call.cpp:957`: expected `0x00000101`, got `0x00000000` (`m.cpu.eax()`);
  - `sync-call/font-enum-stop`, `sync_call.cpp:985`: expected `s_calls=1`, got `0x00000010`.
- Restore: sha256 matched original; `mutA-restore-build.log` exit 0;
  `mutA-restore-ctest.log` `sync-call` Passed (1/1).

### Mutation B — post-sentinel `Unavailable` fails to stop

- Mutation: Unavailable branch `cpu.running = false;` (`gdi32_font.cpp:678`) →
  `cpu.running = true;` (forgets to halt; the shim returns a Normal-looking 0 instead of a
  loud Stop, while still printing the error line).
- Build log: `mutB-build.log` (exit 0).
- Red: `mutB-run.log` → `lift-sync-call: 322 checks, 2 failures`, exit 1:
  - `sync-call/font-enum-post-sentinel-unavailable-loud`, `sync_call.cpp:1036`:
    `oc.kind == Stop` failed;
  - same case, `sync_call.cpp:1037`: `!m.cpu.running` failed.
- Restore: sha256 matched original; `mutB-restore-build.log` exit 0;
  `mutB-restore-ctest.log` `sync-call` Passed (1/1).

Concluding state: original producer sha256
`A34C3DF7FAE1FB25B03CF3BE9A2B27EB1F93B8AEB4DC99FC7BAF3F030D84101D`; final build of both
`lift-sync-call` and `lift-gdi` + final `ctest -R '^(sync-call|gdi)$'` → **2/2 Passed**
(`final-build-sync-call-gdi.log`, `final-ctest-sync-call-gdi.log`). Test binaries therefore
correspond to the restored source; `out` remains OFF / split=8.

---

## 8. ON evidence (log-based; not re-run)

I inspected the implementer's logs and did not re-run the ON CLI build/run (per instruction).
All paths below are in `E:\Projects\amayui-re\.tmp\v13-u2\impl\`.

- boot-240 (`on-boot240.log`):
  - `:258` font log "回调 16 条族名…"; `:259` "枚举完成：16 条族名…".
  - `:3268` `sync-call=18 sync-call-ok=18 sync-call-stop=0` (S4b baseline was 2/2/0;
    +16 from the font callbacks — matches).
  - `:3257` `stop : stopped @ eip=00498AE4（正常结局） — max-frames`;
    `:3259` `frames : 240`;
    `:3261` `table ... misses=0`;
    `:3262` `arena in_use=108595152 peak=108595152 surfaces=21`;
    `:3268` `shim-shell-esp-bad=0`;
    `:3267` `synthetic : 定时器回调=0 续延=0 SEH 派发(raise=0 handler=0 unhandled=0)`.
  - No `[sync-call] ⛔` line in the log.
  - S4b boot baseline had `续延=16` (`.tmp/v13-s4b/impl/boot240.log:3240`); U2's `续延=0`
    is the expected disappearance of the 16 old `GuestCallStack` continuations. The
    §12.6 fingerprint fields (exit / frames / stop EA / arena trio / table misses) are
    unchanged.
- SAVE10 (`on-save10.log`):
  - `:259-260` font 16 callbacks / completion;
  - `:72288` `sync-call=60 sync-call-ok=60 sync-call-stop=0` (S4b baseline 44/44/0; +16);
  - `:72272` `[plugin scenario-save10-field] exit: scenario-save10: survived`;
    `:72277` `stop : plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`;
    `:72288` `shim-shell-esp-bad=0`;
    `:72287` `synthetic : 定时器回调=0 续延=49 SEH 派发(raise=0 handler=0 unhandled=0)`.
  - No `[sync-call] ⛔` line in the log.
  - Note: SAVE10 `续延` moved 67→49 vs S4b (`.tmp/v13-s4b/impl/save10.log:72356`); this is
    not a §12.6 fingerprint field and the scenario has other timing-dependent counters. The
    boot delta exactly matches the 16 migrated font callbacks; the SAVE10 delta is not fully
    explained by 16 alone, so do not treat that counter as an invariant.
- ON generation (`on-build-aot-generated-cli.log`):
  - `:141` `proto-dabi: specialized=1003 skipped=329 of 1332`;
  - no line matching `skip 0x45EAC0`;
  - `:201` `skip 0x45F6C0 proto-dabi v13 S5: call site 0x45F767 matches no migrated shape ...`
    (expected: call site still in U body; no shell slot added).
  - The report's `le_hit_45EAC0` line in `out/aot/lift_aot.part00.ll` could not be
    independently re-inspected now: the tree was restored to OFF and the current
    `out/aot/lift_aot.part*.ll` (timestamp 00:39) no longer contains `45EAC0`. This is a
    re-verification limitation, not a contradiction; the log absence of `skip 0x45EAC0` and
    the runtime 16 callbacks support the U1 precondition. A full ON artifact re-check would
    require re-running the ON generated target (outside this review).
  - Per report, CLI exit was 0; no `exit` line exists in the captured run log, so exit status
    is report-based (log-based verification only).

---

## 9. Git / tree state at end

- `git -C E:\Projects\amayui-re-dev status --porcelain`:
  ```
   M apps/emulator-lift/src/gen/lift_iat.h
   M apps/emulator-lift/src/win32-shim/gdi32_font.cpp
   M apps/emulator-lift/tests/gdi.cpp
   M apps/emulator-lift/tests/sync_call.cpp
  ```
  No staged changes (`git diff --cached` empty), no untracked files, no docs/requirements/
  AGENTS/CTX/corpus/saves edits (none in status/diff). Diff stat: 4 files, 324 insertions,
  15 deletions (matches report).
- `git -C E:\Projects\amayui-re status --porcelain`: empty (only gitignored `.tmp/v13-u2/`).
- Both trees HEAD: `c99a747e868e8fff19484b415fbebc1f112802db`.
- `out/CMakeCache.txt`: `LIFT_AOT_PROTO_DABI=` (empty), `LIFT_AOT_PROTO_DABI_FILE=` (empty),
  `LIFT_AOT_PROTO_DABI_SKIP=OFF`, `LIFT_AOT_SPLIT=8`; final test binaries rebuilt from the
  restored source; final targeted ctest 2/2.
- No commit, merge, reset, rebase or push was performed. Only gitignored files under
  `.tmp/v13-u2/change-review/` (plus this review) were written.

---

## 10. Residuals / observations (none blocking)

1. `gdiTextMetrics`-before-abort ordering delta described in §1.2: acceptable; only affects
   an invalid fallback state when font metrics also fail (old abort vs new return 0); no
   guest-visible side effect from the metrics call.
2. The defensive `Normal && !cpu.running` branch (`:648-652`) is implemented per parent
   decision but has no dedicated test.
3. Test coverage gaps accepted by design/report: sentinel==0 fallback with strong seam;
   font-specific Seh/Redirect/Bail; `pushSyncFrame`-failure Unavailable; non-Normal no-free
   (intentionally not locked).
4. ON evidence is log-based; CLI exit 0 and the ON-time `le_hit_45EAC0` IR line are
   report-based / not re-inspected after the OFF restore.
5. SAVE10 `续延` counter is 49 vs 67 in S4b; outside the §12.6 fingerprint and likely partly
   scenario timing; boot's 16→0 exactly matches the migrated font continuations.
6. Inherited accepted differences: caller-ECX (documented), S4b Stop现场 difference
   (`take_control=false` → pop 24 B / write ret), non-Normal no free, shared
   `callGuestSync` "本段保持旧路" wording (counter-noted), `0x45F6C0` still U body/S5 skip,
   `gdi32!EnumFontFamiliesExA` intentionally not in `shimShellMigrated`.
7. Minor comment wording at `lift_iat.h:164` ("`0x45F6C0` 的 D 体…") could be read as if the
   function were already a D body; context clarifies it is still U body. Non-blocking.

---

## 11. Strongest evidence

- Producer implements the full outcome table with all exits returning before the old path
  (`gdi32_font.cpp:633-719`, old path `:721-787`); old `cpu.calls` abort is restricted to
  `sentinel==0` (`:575-577`).
- Independent targeted tests: `sync-call` + `gdi` = **2/2 Passed**; direct
  `lift-sync-call: 322 checks, 0 failures`.
- Two independent mutation proofs went red on precisely the new semantics (EAX
  polarity/return and post-sentinel loud Stop) and returned green after exact-byte restore
  (`sha256 A34C3DF7…`), with only `gdi32_font.cpp` touched temporarily.
- ON logs corroborate: boot `sync-call=18/18/0`, SAVE10 `60/60/0`, 16 font callbacks each,
  no `[sync-call] ⛔`, §12.6 fingerprints unchanged (log-based).
- Git state: only the 4 expected dev files modified; no staged/untracked/forbidden-tree edits.
