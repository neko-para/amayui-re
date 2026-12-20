# Addendum — local-manual model clarification (2026-12-21)

**Basis.** User clarification after the main review:

1. `AGENTS.md` §11/§12 (emulator-lift is the only maintained implementation/product arm; no native override/third semantic implementation) is scoped to `apps/emulator-lift`. It does not govern this age-engine C++ line. **The F4 policy-conflict finding and all proposed AGENTS updates are withdrawn.**
2. Manual handling is **local within functions**, not whole-function hand-writing. Prologue/epilogue, CFG, ABI/calls, and the rest remain auto-generated; only special instructions / unintelligible offsets etc. are locally hand-written or replaced. The concrete form of manual code is **explicitly deferred**; do not require or over-specify a static manual-function list now.

This addendum supersedes the main report on **F2 (metric), F4 (manual policy), F5 (realism)** and the manual-list/P0 recommendations. Other findings remain as written; see §4.

## 1. Revised F2 — what should actually be measured under local manual spots

The old binary “auto function vs whole-function manual” is no longer the right primary model. A function can be generated automatically around one or more **local manual spots**. Under that model the following metric vector is needed; a single “90–95% functions fully auto” number is ambiguous and should not be the only headline.

### 1.1 Definitions

- **Target closure `N`**: fixed, hashed set of guest functions in the approved target closure. Every function in `N` is in exactly one of three buckets below. No deferred/unmeasured bucket.
- **Structure auto (`A_struct`)**: the function’s prologue/epilogue, CFG/control flow, call edges, typed ABI/signature, and frame/address/stack mapping are produced automatically. **Prologue/epilogue auto (`A_pro`)** is reported separately as a subset; it must not be swallowed by a manual spot.
- **Auto instruction (`I_auto`)**: original guest instruction whose operation, operands, and offset expressions are produced automatically (including an auto-generated call to a general runtime helper). If any part of an instruction/operand/offset is human-supplied, count the whole instruction as **spot instruction** (`I_spot`), not auto, and record the spot.
- **Local manual spot (`S`)**: one localized substitution confined to a contiguous instruction range or an operand/offset expression. A spot that necessarily replaces the prologue/epilogue, changes CFG/control flow, changes a call edge/ABI, or is effectively the whole function body is **not** a local spot; reclassify the function.
- **Three function buckets**:
  1. **FullyAuto** — `A_struct` and `S = 0` and all instructions auto.
  2. **LocalManual** — `A_struct`, at least one local spot, and all non-spot instructions auto. Prologue/epilogue and the rest are still auto.
  3. **WholeManualOrFail** — anything else: `A_struct` is false, a spot is not localizable, the function cannot be generated, or decode/ABI/structure fails. Split the reason internally, but report this as one bucket as requested.
- **Form TBD**: P0 counts spots abstractly (EA/instruction range, original instruction count, reason, whether they touch structure); it does not decide whether the future form is inline C++, a local helper, an offset-expression replacement, etc.

### 1.2 Reported metrics

Report both micro and macro (neither should hide the other):

- **Function buckets**: `FullyAuto/N`, `LocalManual/N`, `WholeManualOrFail/N`; and `LocalManual` absolute count.
- **Structure**: `A_struct/N` and `A_pro/N`. These should be near 100% for all generated functions; whole-function exceptions are a separate, visible cost, not a way to satisfy a manual budget.
- **Instruction level**: `I_auto/I_total` (the main “as much as possible auto” measure), `I_spot/I_total` (manual instruction share; includes all original instructions touched by spots), and instruction counts by category.
- **Spot burden**: total `S`; `S` per function; distribution (`0/1/2/3+` spots); spot instruction-size distribution; `S` per 1,000 instructions; top reasons; number of functions with ≥1 spot.
- **Auto-via-helper vs direct**: report auto instructions implemented via general runtime helpers separately from direct C++ lowering, so helper support is visible and not confused with manual spots. Helpers must be general instruction/idiom semantics, not a per-EA/per-function reimplementation.
- **Per-function table**: `EA / status / A_struct / A_pro / I_total / I_auto / I_spot / S / spot reasons / spot EA ranges`. This is how partial manual is reported without collapsing the function into “manual”.

### 1.3 What the old 90–95% should attach to

The main report flagged the old metric as ambiguous; the local-manual clarification makes the ambiguity worse. The docs must choose and label one mapping:

- **Recommended primary**: attach the “90–95%” (or a new agreed target) to **instruction-level auto** `I_auto/I_total`, with `A_struct`/`A_pro` expected near 100% and `WholeManualOrFail` separately constrained. Also report `S` and `LocalManual/N` as the cost dimension.
- **If the user retains “90–95% of functions”**: define it explicitly as `FullyAuto/N` (no spots), and report it separately from instruction-level auto. A function with one tiny local spot is `LocalManual`, not `FullyAuto`. Do not call it “auto” in one table and “manual” in another.
- **Do not** keep an unlabeled “90–95% manual/auto functions” figure while also allowing local spots; that is exactly the metric that becomes ungameable only once the denominator and unit are pinned.

The old 5–10% manual budget also needs an explicit unit: **manual instruction share (`I_spot/I`)**, **functions with local spots (`LocalManual/N`)**, or **spot count share**. P0 should report all three; the plan should pick one as the gate. They are not interchangeable (a few large spots differ from many one-instruction spots).

### 1.4 Anti-gaming rules for the local-manual model

1. **Fixed closure, complete accounting.** Every function in `N` has a bucket and every instruction is auto or spot. No function can be omitted to improve the rate.
2. **Spot locality is structural, not a label.** A “spot” that covers prologue/epilogue, several control-flow regions, the call/ABI structure, or most of the function body is not a local spot; it goes to `WholeManualOrFail` (and should be flagged). This prevents “one giant spot per function” being counted as a small local manual cost.
3. **Count original instructions, not replacement size.** A spot’s original instruction range counts as `I_spot`; a replacement that is shorter or longer does not shrink the guest-instruction denominator.
4. **Partial operand/offset manualization counts as spot.** If a human supplies an offset/operand inside an otherwise auto instruction, count that instruction as spot (and report it as an offset spot) rather than silently keeping it in `I_auto`.
5. **No hidden helpers.** General auto helpers are legitimate and count as auto; per-EA/per-function hand-written helpers are manual spots/whole-function manual. Report helper use separately.
6. **Report spot size and count.** Spot count alone can be gamed by grouping many instructions into one spot; instruction share alone can be gamed by keeping spots small in huge functions. Report both, plus per-function distribution.
7. **No “manual” reset to auto.** Surrounding auto code does not make a function `FullyAuto`; it is `LocalManual` when it has a spot.
8. **Manual code still has to meet the output contract once its form is designed.** No guest registers/EFLAGS/FENV/x87/SSE state in generated or manual code; typed ABI; same base/arena/stack contract. The form is TBD, but this invariant is not.

## 2. Revised F4 — manual policy (withdrawn as a blocker)

The original F4 is folded into the clarification:

- **Withdraw** the policy-conflict finding against `AGENTS.md` §11/§12. Those rules are for emulator-lift and do not govern this line; **do not** propose an AGENTS update for this target.
- **Withdraw** the static manual-function list recommendation. Manual handling is local; there is no whole-function override list to design now.
- **Keep only the deferred residual**: the form of local manual code is TBD. P0 should inventory local spots (EA/range/reason/whether structural) without prescribing inline C++, helper, offset-expression, or a new override framework. When the form is chosen later, it must not introduce a generic runtime override registry or allow a “local” spot to become a whole-function replacement.
- A function that cannot be generated with structural auto remains `WholeManualOrFail`; that is a measurement bucket, not a license to move functions into whole-function manual. The target clearly prefers local spots; whole-function fallback should be rare and visible.

## 3. Revised F5 — realism under local manual spots

The old function-level census remains useful, but its interpretation changes:

- Old whole-binary data: `1,039/5,577` function groups (~18.6%) contain at least one B/C/D instruction; x87 is 482 functions, SSE/SSE2 34, MMX 28; EH material reports 817 EH functions and 39 SEH4 frames (`instruction-census.md:339`; `03-instruction-codegen.md:48-52`). This no longer directly implies “≥18.6% manual functions”, because a hard instruction can become a local spot inside an otherwise auto function. It does mean the hard categories must be **localizable** or supported by auto helpers.
- **New P0 question: localizability.** For each hard category, count functions where it appears and classify:
  - local-only (can be isolated to a spot without touching prologue/epilogue/CFG/calls/ABI/frame);
  - structural (affects prologue/epilogue/CFG/calls/ABI/frame) → likely `WholeManualOrFail`;
  - auto-helper-able (general instruction/idiom helper; not a manual spot).
  This is the key data the old census does not have.
- **Expected problem areas under the local model** (all need P0 counts, not assumptions):
  - **EH/SEH**: often changes prologue/epilogue, CFG, landing pads, or ABI. Even if the instructions are few, the function may not be `LocalManual` because its structure is not auto. This is the main risk to “prologue/epilogue and the rest auto”.
  - **x87/SSE/fenv**: x87 sequences may be contiguous and spot-able, but ST0 return ABI, x87 stack, 80-bit/rounding semantics, and dynamic `fldcw`/MXCSR can affect structure/ABI. `fldcw`/`fistp` cast idioms can be auto helpers; non-idiom uses may be local spots or whole-function fallback. Count both.
  - **Indirect/vtable calls**: a call site may be a local typed spot, but typed signature/dispatch is also required automatically (F3 remains). If a function cannot be typed at all, it is not saved by a local spot.
  - **Address/LEA/stack/frame**: mostly structural; offset spots may be local, but if the frame/address mapping is not automatic, the function is `WholeManualOrFail`.
  - **Flags**: local condition/value spots may be possible; architectural flag state crossing blocks/calls remains structural and should be counted.
  - **Basic instructions** (`shl`, `push`, `mov`, `dec`, `lea`, `fld`, `imul`, `movzx`, etc.): these must be **auto**, not manual spots. The current pipeline’s failures on these (coverage JSON top failures) still show a broad auto-support front-end gap; they must not be used to inflate the “manual spot” budget.
- The old current-pipeline baseline (43/1332 generated; 955/1332 analysis failures in the old coverage artifact) remains evidence of distance, not a forecast of manual spots for the new emitter.
- **Top-line realism**: with local spots, instruction-level auto can plausibly be higher than the old function-level “fully auto” rate; the binding constraints become (a) structural auto/prologue-epilogue rate, (b) whole-function manual/fail count, and (c) manual spot/instruction share/localizability, not the raw count of functions containing a non-A instruction. The plan should say this explicitly instead of mapping `1,039/5,577` directly to the 5–10% budget.

## 4. Findings that remain valid unchanged

- **F1 closure/denominator**: unchanged and more important; local-spot metrics still need a fixed closure and ownership rules. The old AOT closure and deleted coverage probe remain insufficient.
- **F3 typed indirect dispatch**: unchanged. Local call-site spots may reduce some work, but automatic functions still need typed calls, call-site ABI inference, and a defined guest-address→typed-pointer mechanism; the “call-arg attribution” vs ABI-detection ambiguity remains.
- **F6 shim/runtime reuse**: unchanged. Local manual spots do not fix the `X86&`/`ShimCall&`/guest-stack coupling or the risk of importing guest register/FPU state; the reuse matrix/shim survey remains necessary.
- **F7 FP/platform**: unchanged in substance. Local spots may handle rare idioms, but x87/SSE/fenv semantics, D1/D9/D11 decisions, platform helper availability, and whether helper internals may use host FENV/MXCSR still need explicit answers; the manual form is TBD.
- **F8 host stack/LEA/base signature**: unchanged. Local spots do not remove the need to keep prologue/epilogue/frame/address mapping automatic and to define the generated `base` signature and arena stack.
- **F9 EH/SEH, varargs/callbacks, TLS/threads/atomics, startup/CRT**: unchanged, with a sharper P0 split: localizable vs structural/whole-function vs auto-helper. Deferred classes still need denominator and runtime fail-loud rules.
- **F10 estimate protocol**: unchanged. The old 25–40 / 30–55 / 40–70/60–90 figures remain retired references, not the local-manual budget. No new estimate until the closure/metrics/P0 data and a representative spike exist; P0/spike ordering still needs fixing.
- **F11 doc inconsistencies**: unchanged except the AGENTS/no-native-override policy items are dropped. Still fix “二审” vs “三审”, “低层 C++ 语义” vs “真 C++ 语义”, stale “confirm use age-engine” questions, “no new infrastructure” vs required P0/emitter, truth pointers, and uncommitted working-tree docs.
- **F12 code reuse/migration**: unchanged. The current age-engine still emits `r_eax`/`f_cf`; tests expecting that shape must be migrated; current analyzer/emitter fails on basic instructions; the salvage/incompatible matrix is still needed. Local spots do not make basic instruction support optional.
- **F13 docs provenance/observability**: unchanged; closure/census/coverage claims still need commands, hashes, and a tracked baseline.

## 5. Revised minimal P0 spec (local spots, no whole-function manual default)

P0 remains a read-only measurement, not implementation, and should allow a one-off census script/probe without creating a product pass/ledger/registry (subject to the earlier user question about tooling). Its output is a dated report plus a machine-readable per-function table.

### Per-function record

- Identity/provenance: EA, module, function kind (normal/EH chunk/funclet/handler/thunk/mid-entry), root tag, owner/ranges, address-taken/callback/export.
- **Structure**: `A_struct`, `A_pro` (prologue/epilogue auto), whether CFG/calls/ABI/signature/frame/address are auto; reason if not.
- **Instructions**: `I_total`, `I_auto`, `I_spot`, `I_auto` via general helper vs direct; width/operand families and decode failures.
- **Local spots**: for each spot: EA/instruction range, original instruction count, reason category (x87/SSE/fenv, flags, address/LEA/frame/offset, indirect/vtable/ABI, EH/SEH, varargs, TLS/atomics, decode, other), whether it touches prologue/epilogue/CFG/call edge/ABI/frame (must be “no” for `LocalManual`; otherwise reclassify), and a placeholder for the future manual form (TBD).
- **Hard-category/localizability**: for each category present: local-only / structural / auto-helper-able / unknown; count functions and instructions in each.
- **Bucket**: `FullyAuto` / `LocalManual` / `WholeManualOrFail`, with reason for the latter.
- **Current pipeline baseline** separately (extent/analyze/ABI/call plan/generate and first failure); do not use its support gate to define the new target's manual spots.

### Aggregates / decision outputs

- `N`; bucket counts/rates; `A_struct/N`; `A_pro/N`; `I_auto/I_total`; `I_spot/I_total`; `S`; `LocalManual/N`; spot-size distribution; reasons; functions with ≥1 spot; helper-required vs manual-spot split.
- **Localizability report** by hard category: how many functions can keep structure auto and use local spots vs how many fall to `WholeManualOrFail`.
- **Gaming checks**: all functions accounted; every instruction auto or spot; no structural spot mislabeled local; no whole-function manual hidden in local bucket; spot instructions counted from original guest instructions; no excluded hard functions.
- **Go/no-go**: report the metric vector and the manual budget unit chosen by the user. If `WholeManualOrFail` is high, or structural auto is not near complete, or the chosen manual budget exceeds the agreed limit, stop and re-decide rather than expanding auto scope or hiding spots. No new person-day estimate before P0 + representative spike; the spike should include representative local-spot cases and whole-function-fail risks, not only a simple function.

### What P0 must not do

- It must not require or design the final manual code form, a static manual-function list, or an override framework.
- It must not count a whole function as “manual” merely because it has a local spot.
- It must not classify basic auto-supported instructions as manual spots to make a target look easier.
- It must not count a structural/prologue/ABI change as a local spot.

---

**Summary:** the clarification removes the AGENTS policy conflict (F4 withdrawn) and changes the model from whole-function manual to local spots. The metric should therefore be a vector: structure auto (including prologue/epilogue), instruction-level auto rate, local spot/instruction share, and the three function buckets. “90–95%” must be explicitly attached to one unit (recommended: instruction-level auto; `FullyAuto/N` only as a separate secondary metric). P0 must count local spots and localizability by hard category, not assume whole-function manual; the manual form stays TBD. F1/F3/F6/F7/F8/F9/F10(except estimate details)/F11(except AGENTS items)/F12/F13 remain valid.
