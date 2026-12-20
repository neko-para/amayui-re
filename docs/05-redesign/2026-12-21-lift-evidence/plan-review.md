# Adversarial review — 2026-12-21 AGE x86→C++ lift plan / scope

- **Date**: 2026-12-21 (Asia/Shanghai)
- **Worktree reviewed**: `E:\Projects\amayui-re` (`main`, `HEAD` `6a889a40`). The 2026-12-21 scope docs are **uncommitted working-tree files**: `git status --porcelain` shows 6 modified tracked files and 2 untracked files (`2026-12-21-lift-plan-audit.md`, `2026-12-21-lift-technical-plan-revision.md`). The old 2026-12-17 docs, `apps/age-engine/README.md` and `IMPLEMENTATION_STATUS.md` have uncommitted preface changes. This review is of that working tree.
- **Scope**: read-only. No product code, tests, truth docs, data, or requirements were modified. No build, CTest, pnpm test/verify, or mutation run. The only file written is this report.
- **Method**: read the two 2026-12-21 docs, the 2026-12-17 plan/design/verification material they cite, `AGENTS.md` §§10/11/12/18, `apps/age-engine` README/status and selected code/tests, and the retained `apps/emulator-lift` shim/runtime interfaces for the reuse boundary; checked file existence/absence and git state with read-only commands.

## Verdict

**Directionally consistent, but not yet a well-defined measurable plan.**

The two 2026-12-21 docs agree on the main direction: true C++ semantic output (no guest register file, EFLAGS, FENV/x87/SSE control/state in generated code), typed C++ calls, dynamic typed vtable/function-pointer dispatch without static target resolution, no reuse of the emulator-lift x86 AOT codegen, corpus-limited 90–95% automatic + 5–10% hand-written functions, P0 coverage census before implementation, and no new generic pass/ledger/coverage/registry framework. I found no evidence that the target is internally contradicted on its *core* thesis.

However, the plan currently has four structural gaps that make the 90–95% target unverifiable or gameable as written:

1. **The target closure/denominator is not defined**, and the “existing manifest/closure/instruction census” it tells P0 to use is either the old AOT component-root closure, a non-machine-readable 2026-12-17 report, or a generated artifact whose producer was deleted.
2. **The success metric is ambiguous and has no correctness/shape gate.** “Whole-function automatic” plus “≥95% instruction coverage inside automatic functions” is either vacuous or refers to a different denominator; “no guest registers” is currently checked by naming (`r_eax`, `f_cf`), which a rename can evade.
3. **The typed indirect-call/vtable contract is under-specified** and one scope exclusion (`call-arg semantic attribution`) directly conflicts with the required ABI detection at call sites and the old design’s reason for T0–T5/Invoker machinery.
4. **Manual 5–10% integration is not defined** and conflicts with the repository’s active no-native-override policy in `AGENTS.md` §12.5/§12.8; `AGENTS.md` §11/§12 also still says `apps/emulator-lift` is the only maintained implementation / only product arm.

Two more large feasibility risks are visible before P0:

- The **current age-engine instruction support is much narrower than “most instructions are trivial”**: its own coverage artifact shows 955/1332 roots failing at analysis, including first failures on `shl`, `push`, `mov`, `dec`, `lea`, `fld`, `imul`, `movzx`, etc. This does not prove the new emitter will be expensive, but it disproves any assumption that the current analyzer/codegen is close to the target.
- **“Copy emulator-lift shims/runtime, only rewrite the ABI boundary” is a false simplification.** Emulator-lift shims are `void(X86&, ShimCall&)`, read arguments from the guest stack, write EAX, manipulate guest `esp`/`eip`, and use guest-callback continuation stubs; `X86` itself contains `r[8]`, `eflags`, `eip`, `fpu` (x87), `xmm`, and `mxcsr`. Copying that runtime risks reintroducing the exact state the target forbids, and adapting each shim is real work.

**Bottom line for the next step:** P0-first is the right order, but P0 as currently specified is not executable against “existing data” in this worktree. Before P0, the target closure, the function-level/instruction-level metric, and the manual-function policy need to be pinned down. P0 should be allowed to use a one-off read-only census (not product infrastructure); if the user insists on existing artifacts only, P0 can produce a coarse legacy estimate, not the 90–95% measurement.

---

## Findings, ordered by severity

Severity labels: **Blocker** = must be resolved before P0 or the target can be evaluated; **High** = likely to invalidate the boundary/estimate if left unresolved; **Medium** = plan/documentation defect or migration risk; **Low** = hygiene.

### F1 — Blocker: target closure/denominator is undefined; “existing manifest/closure/instruction census” is not a current, reproducible per-function dataset

**Confirmed by reading.**

The audit and revision both tell P0 to use existing data and to create no new infrastructure:

- `docs/05-redesign/2026-12-21-lift-plan-audit.md:32-36`: target set uses “现有 manifest/closure/instruction census”, no new pass/ledger/registry.
- `docs/05-redesign/2026-12-21-lift-technical-plan-revision.md:25-28`: same; `:118-120`: P0 uses existing data.
- The audit at `:140-145` calls P0 a 1–2 day census.

But in the worktree:

- The only in-repo closure consumed by age-engine coverage is **`apps/emulator-lift/aot/closure.txt`**: its header (`:1-15`) explicitly calls it **“Shape A 静态 lift 的分量根”** (component roots), one root per hex EA, with manually overlaid `ida-fn-start`; it is tied to the old AOT baseline the target says not to use as codegen baseline.
- The retained coverage artifact **`apps/age-engine/out/coverage/closure-coverage.json`** uses that old closure: `:3-15` says unit=`unique-root-ea`, 1332 roots, tags `pe-entry=1`, `call-target=956`, `indirect-entry=276`, `ida-fn-start=99`; `:17-26` says `function_table: local-abi-index/non-product/no-extents/no-manifest`, `module_id_role: test-fixture`.
- That artifact’s producer, `apps/age-engine/tests/coverage_probe.cpp`, **does not exist in the current tree** (`Test-Path` false), and `git log -- apps/age-engine/tests/coverage_probe.cpp` shows it was removed by `ccfd5f6e` (“refactor: remove barrier and coverage infrastructure”). The JSON is in gitignored `out/` and is from 2026-12-20. Its `stage_success` (`closure-coverage.json:28-33`) is 1190/235/108/54/43 and its headline buckets (`:46-54`) are 142 extent-incomplete, 955 analyze-failed, 127 abi-failed, 54 call-plan-failed, 11 generate-failed, 43 generated. An older local log (`.tmp/age-engine/winmain-evidence/impl-03-coverage-real.log`) records 2/1332. These are **old-pipeline, old-closure, non-product** numbers.
- The 2026-12-17 instruction census is a **markdown report**, not an available raw dataset: `docs/05-redesign/2026-12-17-lift-verification/instruction-census.md:35-44` reproduces via `.tmp/redesign-verify/instruction-census/census.py` and related scripts; `.tmp/redesign-verify` **does not exist in this worktree**. Its counts are whole-binary AGE totals, not the target closure and not per-function closure records.
- There is no current definition in the 2026-12-21 docs of: target module scope (AGE only? AGERC?), function vs root unit, whether startup/CRT/EH functions are in the denominator, how EH chunks/funclets/handlers/mid-entry roots are counted, or how roots are mapped to owning functions. `closure.txt` is explicitly not a proven function set; its old coverage design (`tmp` evidence) warns roots are component roots and not ownership-proven function entries.

**Why this matters.** A 90–95% “function-level” rate is meaningless if the denominator is a component-root list from the old AOT or is changed between measurements. Hard functions can be excluded simply by not putting them in the closure. P0 as written cannot answer “which functions/shapes are in the target and how hard are they?” from the existing artifacts; it can only report old closure-root stage counts.

**What would fix it.** Before P0, define and pin the target closure with a hash and explicit inclusion rules (see §5). Either (a) explicitly choose the legacy AOT closure, convert/tag each root as a function/handler/funclet/mid-entry and account for ownership, or (b) define a current execution/function closure from PE entry/exports/call targets/address-taken/callbacks using existing 01/02 data. Label old-closure numbers as legacy estimates, not the target metric.

### F2 — Blocker: success metric is ambiguous/vacuous and has no correctness or semantic-shape gate

**Confirmed by reading; assessment of gameability is inference.**

The audit/revision define:

- `2026-12-21-lift-plan-audit.md:33-35`: main metric = whole-function auto-generated compilable/runnable / target closure; auxiliary = “自动生成函数内指令级自动覆盖 ≥95%”; manual functions listed by EA/reason.
- `2026-12-21-lift-technical-plan-revision.md:25-28`: same; `:29-31`: no full x86 coverage, low-frequency/hard shapes go manual.
- The target says generated C++ must contain no guest registers/EFLAGS/FENV, and calls must be typed.

Problems:

1. **“Instruction-level auto coverage ≥95% *inside automatic functions*” is vacuous** if an “automatic function” means a whole function with no manual code: by definition 100% of its instructions are auto-generated. If the intended metric is across the whole closure (so that manual/hard functions do not hide most of the instructions), the wording must say so and define the numerator/denominator. If partial auto + manual functions are allowed, that contradicts “整函数自动生成” and needs an explicit third status.
2. **“Compilable” vs “semantically true C++” vs “runnable” is not defined.** The revision says “可编译的真 C++ 语义代码” (`:25-29`), the audit says “可编译/可运行” (`:34`), and the repo decision `D6` (`docs/05-redesign/2026-12-17-lift-verification/decisions.md:18`) says there is no independent oracle and no bit-identical state requirement. The plan must distinguish:
   - compile/link;
   - static semantic-shape checks (no guest register/EFLAGS/FENV/x87/SSE state, no guest stack pointer, typed calls, no silent stubs/drops);
   - behavior on known paths (smoke).
   Coverage of generation is not proof of semantic equivalence.
3. **“No guest registers/EFLAGS” is currently evidenced by forbidden names, not semantic shape.** The audit cites existing tests expecting `r_eax`, `f_cf`, `f_of` (`2026-12-21-lift-plan-audit.md:52-64`; actual tests cited below). A generator could rename `r_eax` to `v0`, keep an 8-element mutable register array, or keep a `bool` flag state and pass a name grep. The plan needs a semantic invariant/gate: no mutable per-function guest register file or flag state that survives as architectural EFLAGS, no guest ESP/EBP state, no guest x87 stack/MXCSR register state; conditions are C++ expressions; calls are typed; all instructions are either emitted or fail closed. A C++ local bool holding a computed condition is fine for the target; a `f_cf`-style architectural flag variable is not. The docs should state this distinction.
4. **No rule for complete accounting.** Every function in the pinned closure must have exactly one status: Auto, Manual, or Fail; no unmeasured/deferred bucket. A manual list capped at 10% is only meaningful if the other 90–95% are actually auto and the remainder cannot silently disappear.

**Why this matters.** The exact metric/procedure is the only thing preventing “90% auto” from being achieved by excluding hard functions, renaming register state, stubbing unsupported instructions, or counting manual partial code as auto.

**What would fix it.** Add an explicit metric definition (see proposed text in §4) with `N = pinned closure`, `Auto`, `Manual`, `Fail`, `Auto+Manual+Fail=N`, `Manual/N ≤ 10%`, `Auto/N ≥ 90%`, instruction-level denominator over the whole closure, plus static shape and known-path gates. State that coverage is a generation metric, not semantic equivalence.

### F3 — Blocker/High: typed indirect-call/vtable/function-pointer/callback contract is under-specified and conflicts with the “no call-arg attribution” exclusion

**Confirmed corpus-scale problem; design gap is inference.**

The target requires typed C++ calls and dynamic typed dispatch without static target resolution or FFI (`2026-12-21-lift-technical-plan-revision.md:19-20,69-77`). The old design’s data shows the scale:

- `docs/05-redesign/2026-12-17-lift-module-design/02-function-abi.md:150`: 20,491 calls; `call reg` 3,028; memory-indirect 15; `call ds:global` 13; vtable 323 / ~2,411–2,427 slots; `call reg` sources include 2,631 object/vtable, 167 IAT, 36 call-return values, 182 “no writer visible”, 12 other. (These are background readings from the old audit, not independent current counts.)
- `02-function-abi.md:34-41`: the old ABI design specifically used T0–T5, ABI-id tags, typed trampolines, `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`, and a T4 approval list to handle indirect/unknown targets.

The new plan simultaneously says:

- ABI detection is required at **function body + call site** (`revision:47,69-77`), and calls must be typed;
- do **not** do static vtable/object/vtable-slot target resolution, **call-arg semantic attribution**, or early-push/this-setup/local-address semantic attribution (`revision:101`; audit `:98-104`);
- no FFI / arbitrary-argument dispatcher, no ABI-tagged runtime dispatch (`revision:19-20,77,102`).

There is a genuine distinction between:

- **(A) mechanical call-site ABI/layout analysis** (which values are arguments, where `this` is, return width/type, varargs/arg-area, stack cleanup — needed to emit a typed call), and
- **(B) semantic attribution of objects/vtable targets/`this` identity and static target resolution** (not required by the new target).

The current text excludes (A) along with (B), which would make typed call-site generation impossible. If the intended exclusion is only (B), the docs must say so. That is a wording fix, not a blocker by itself.

The deeper missing piece is **how a guest 32-bit function value becomes a typed host C++ call target**. The old design used a function address table plus ABI tags/trampolines; the new plan wants manual vtables/typed function pointers and no static target resolution. Those can work only if there is an explicit contract for:

- deriving the expected C++ function-pointer type at each indirect call site;
- mapping a 32-bit guest function address (or vtable slot) to a correctly typed host function pointer;
- handling a vtable slot used with more than one expected signature, a call-return address, a no-writer target, a callback/shim target, or a `GetProcAddress` result;
- failing closed when the signature cannot be determined;
- IAT direct calls (known typed imports) which should remain direct typed calls, not be conflated with unknown vtables.

Without this, either the generated code casts arbitrary guest addresses to arbitrary function-pointer types (not a typed-call guarantee) or it silently reintroduces a generic ABI-tagged dispatcher (the thing the target forbids). “Manual vtable” alone does not cover 3,000+ `call reg` sites; and manual tables themselves need a representation and a count.

**What would fix it.** Add a subsection specifying the typed dynamic-dispatch contract (proposal in §4) and separate IAT/direct/indirect/varargs/callback categories. P0 must count, per closure function, indirect sites by source category and whether a call-site signature is mechanically inferable without target resolution. If most functions with vtable calls cannot be typed without target/type analysis, the 90–95% target may need to change or the manual budget must include those tables/functions.

### F4 — Blocker/High: manual 5–10% integration is undefined and conflicts with active AGENTS no-native-override policy

**Confirmed by reading.**

The new docs say:

- manual functions are the remaining 5–10%, EA + reason + hand-written C++, same typed ABI/function table, explicitly not silent skips, not a generic override/third-semantic framework (`2026-12-21-lift-technical-plan-revision.md:25-28,90-94`; audit `:32-38`).
- The old AOT `native override` was removed repository-wide; AGENTS §12.5 says so (`AGENTS.md:306-307`), and §12.8 says the AOT arm has only IR + shim, “no third semantic implementation (a host C++ reimplementation of an EA is the third)”, and native override was removed (`AGENTS.md:332-338`). Replacing an EA’s implementation must be a build-time decision (closure/IR) and reviewed, but the old mechanism is gone.
- The repository also says `apps/emulator-lift` is the **only maintained implementation** (`AGENTS.md:228`) and the only product arm (`AGENTS.md:241`). The new target’s carrier is `apps/age-engine` (current target prompt; audit `:149`, revision `:137` still ask the user to confirm it).

The 5–10% manual C++ list is, in substance, a per-EA host reimplementation. That may be exactly what the user now wants, but it is a **policy change** from the old no-native-override rule, not something that can be introduced by a new docs preface alone. The plan must:

- define the manual list as a **static build-time reviewed list** (not a runtime registry, not a generic framework): EA, function kind, same typed C++ declaration/symbol, reason, evidence, owner;
- define how it integrates with the same typed function table and the same link/symbol namespace (e.g., generated declaration header + manual TU; duplicate/missing entries fail the build; no runtime EA branch; no emitter per-EA branch);
- state how manual functions access guest memory/base/ABI and that they obey the same no-guest-register/EFLAGS/FENV output invariants;
- decide whether manual ABI descriptors/vtables count toward the 10% (function-only budgeting would hide substantial manual table work);
- explicitly reconcile with `AGENTS.md` §12.5/§12.8 and §11/§12 (likely on `main`, after user approval), or state that the old AOT rule is scoped to `apps/emulator-lift` and the manual list is a new build-time mechanism.

**What would fix it.** A short “manual list contract” section plus an AGENTS update. The existence of a reviewed static list is compatible with “no generic override framework”; the current docs do not yet spell out that it is only that.

### F5 — High: 90–95% is not established; function-level hard-shape share may exceed the 5–10% manual budget

**Confirmed data + inference.**

The old whole-binary instruction census gives both a reassuring and an alarming reading:

- **Instruction level**: non-A union is 22,812 / 359,134 = 6.35% (`docs/05-redesign/2026-12-17-lift-verification/instruction-census.md:102-109`). This supports “most instructions are simple”.
- **Function level**: the same report’s §1.8 says **1,039 of 5,577 function groups (~18.6%) contain at least one B/C/D instruction** (`instruction-census.md:339`); x87 is 482 functions, SSE/SSE2 34, MMX 28; EH material reports 817 EH functions and 39 SEH4 frames (`03-instruction-codegen.md:48-52`; `02-function-abi.md:155`). These are whole-binary/group-level upper bounds, not the target closure, and categories overlap; they do not prove manual >10%. But they do prove that “only a few points need extra design” at the function level is not established.
- **Current age-engine pipeline** (old x86-level emitter, not the new target) fails badly on common forms: `closure-coverage.json:46-54` records 955/1332 analysis failures; `:59-90` lists top first-failure categories including `shl` 149, `frame_prologue push` 104, `eh_frame_prologue mov` 103, `push` 59, `dec` 54, `lea` 45, `fld` 36, `imul` 34, `movzx` 34, `inc` 23, `neg` 21, `cdq` 20, `movsd` 19. This is not a prediction of the new emitter (which may encode these as direct C++ operations), but it directly contradicts any assumption that the retained analyzer/facts are close to the target and that the new work is only the hard “few points”.
- The audit's “预期是：绝大部分指令是 trivial 的 C++ 操作；只有 ABI/调用、取整/fenv、地址/栈/vtable 等少数点需要额外设计” (`2026-12-21-lift-plan-audit.md:27`) is a hypothesis, not a P0 observation. Even if most instructions are trivial to express, implementing the full front-end and proving function-level 90–95% is a broader task.

**Why this matters.** The 5–10% manual budget may be consumed by functions containing EH/SEH, x87/fenv, vtable/unknown ABI, address-taken frames, etc. If those functions are in the closure and not automatically handled by helpers, the target is not achievable at 90–95% auto. P0 must quantify the intersection. The current plan lacks a stop/go: it says “if the 5–10% contains many special shapes, the manual list exposes cost” (`audit:142-143`; `revision:130-133`) but does not say what happens if manual candidates exceed 10%.

**What would fix it.** Make P0 report: (a) hard-category function counts in the pinned closure; (b) overlap of categories; (c) for each category, whether the agreed automatic helper surface covers it; (d) manual candidates under that surface. Add a rule: if the P0 manual candidate set exceeds the approved 10%, stop and re-decide (increase budget, narrow the required closure, or expand automatic support); do not silently broaden auto scope or exclude functions.

### F6 — High: “copy emulator-lift shims/runtime, only rewrite the boundary” is a false simplification

**Confirmed by reading the retained code.**

The plan says it may copy/adapt emulator-lift’s shim body/loader/memory/runtime and only rewrite the ABI/argument boundary (`2026-12-21-lift-technical-plan-revision.md:38,85-88`; audit `:95`). The actual interface is deeply guest-state-coupled:

- `apps/emulator-lift/src/core/shims.h:47-59`: a shim call has `X86* cpu`, `Conv`, `argc`, `result` (EAX), `ret_ea`, `stdcall_bytes`, `take_control`; “arguments are on the guest stack: `[esp]` = return address, `[esp+4+4i]` = arg i”. `:76-89`: `ShimCall::u32/i32/str/wstr/bytes` read guest stack/guest memory; `ShimFn = void (*)(X86&, ShimCall&)`.
- `apps/emulator-lift/src/core/x86.h:177-201`: `X86` contains `r[8]`, `eflags`, `eip`, segment selectors, `fs_base`/`gs_base`, `X87State fpu`, `xmm[8][4]`, `mxcsr`, `ShimState shim`, and service pointers (`mem`, `heap`, `handles`, `shims`, ...). `X87State` includes x87 control/status/tag and doubles (`:63-77`).
- `apps/emulator-lift/src/win32-shim/kernel32_process.cpp:409-447`: shims have signatures like `shimGetModuleHandleA(X86& cpu, ShimCall& call)` and use `X86`/guest memory. `x86.h:82-107` documents guest callback continuation via guest `esp`/`eip` and a registered continuation stub, with `take_control`.
- The old runtime’s `shim` call model is therefore a stack/register/trampoline model, not a typed host-call model. Adapting a shim requires rewriting argument/return access, guest memory access, callbacks/continuation, and error/trap behavior; it is not “copy body, change boundary”. Some pure-computation shims may port cleanly; many will not.
- Copying `X86`/runtime also risks reintroducing guest register/EFLAGS/x87/XMM/MXCSR state as a hidden “third semantic source” behind helpers, contrary to the target’s no-state goal. `age-engine` already has its own base-first memory helper/arena and runtime subsets (`apps/age-engine/README.md:33-40,192-194`; module table at `:47-61`), so "copy emulator-lift runtime" may also duplicate/conflict with the current architecture.

**What would fix it.** Add a **reuse matrix** and a shim-adaptation survey to P0: inventory imports/shims used by the target closure; classify each as pure (easy adapt), guest-memory/stack/state-coupled, callback/trampoline, or host-varargs; decide whether to adapt from emulator-lift or keep age-engine’s partial runtime; state explicitly that `X86` guest state is not allowed to flow into generated values or public ABI, and whether helper internals may use it. Do not count host shims in the guest-function 90–95% denominator; report them separately.

### F7 — High: x87/SSE/fenv/rounding semantics, deviations, and platform contract are not carried into the new plan

**Confirmed by reading old decisions/census; design gap is inference.**

The target forbids FENV/x87/SSE control/state in generated C++ and requires rounding/conversion semantics as C++ values/helpers, but the 2026-12-21 docs only say the helper form is “to be confirmed” and that `src/fp` is missing (`audit:65,115`; `revision:79-83`). They do not carry over the 2026-12-17 decisions:

- `docs/05-redesign/2026-12-17-lift-technical-plan.md:84-86`: FP semantics unified to `double`, default fenv, no x87 80-bit/rounding-mode/FP flags; `decisions.md:21,23` (`D9`/`D11`): x87→double is the recorded user decision and must be registered as a deviation; UB choices are allowed/crash optional.
- `decisions.md:13` (`D1`): win x64 and macOS arm64 are equally important. The new plan does not state the platform matrix or helper availability.
- `AGENTS.md:319` (§12.6): any x87/FP precision deviation must be explicitly decided in requirements/docs, not left as an implementation detail.
- Old census: x87 18,675 expanded instructions/482 functions, SSE/SSE2 1,056/34, MMX 950/28, MXCSR 22; `fldcw` 110/30 with 47 cast pairs/3 non-paired `fistp` (`03-instruction-codegen.md:49`; `12`/`09` docs). These are not all CRT-only; the target closure must be intersected.

The new plan is internally ambiguous on the key point: generated C++ may contain no FENV/x87/SSE control/state, but a helper that implements guest rounding/conversion may need a host rounding mode/MXCSR or `fesetround` internally. If that is allowed, the plan should say so (and what generated code/ABI sees); if not, the helper must be implemented with pure integer/FP bit logic, which is a larger design. Also, without an explicit x87→double/default-fenv statement, “TRUE C++ semantics” is ambiguous between C++ abstract-machine semantics and bit-exact x86 FP semantics. `D1`/`D6`/`D9`/`D11` need to be restated or explicitly superseded.

**What would fix it.** Add an FP/fenv/policy subsection to the revision: what “true C++ semantics” means for x87/SSE, whether D9/D11 remain, what deviations are registered, what rounding helpers do, whether helper internals may touch host FENV/MXCSR, platform targets/helper availability, and P0 counts for FP/fenv functions in the closure. Also state the status of unpreventable host-FENV variation.

### F8 — High: host stack in arena / LEA / address-taken is an unstated prerequisite; generated signature and `base` contract are missing from the new docs

**Confirmed by reading old plan/current README; design gap is inference.**

The target says address analysis is needed because “host stack in arena” (`audit:26`), and the revision says `host stack in arena`/LEA/address escape generate C++ values/arena handles (`revision:67`). But the new plan does not restate the 2026-12-17 mechanism or state that it is still a requirement:

- old plan `:43-48`: stack frame in the 4G arena; enter lifted code with host stack pointer in that region; only address-taken locals/params/`this` materialize in arena; host ABI frame metadata is not guest-visible; alloca/VLA/stack pointer/`va_list` need special handling.
- Current age-engine generated functions take `base` as the first host parameter, followed by guest params; memory helpers are base-first and there is no global base (`apps/age-engine/README.md:33-40,192-194`). The new docs never state whether the new true-C++ functions keep that signature, how manual functions obtain `base`, or how `base` is threaded through callbacks/shims.
- Current status lists address-escape locals, uninitialized/SEH local reads, EBP+index frame writes, LEA/FramePlan, and 8-bit/RMW forms among the blockers (`apps/age-engine/IMPLEMENTATION_STATUS.md:15-17`); the current emitter rejects LEA/ESP forms (`apps/age-engine/src/codegen/function_validation.cpp:246-260,300-339`).

If generated functions use a normal host stack, the low 32 bits of a host local address are not a valid guest handle. If they use an arena stack, the generated code must run on that stack even through host shims/callbacks, and the 4G base/stack switch must be preserved. The plan needs an explicit decision and design; this is not just an implementation detail, because it changes the generated function ABI and the call/stack analysis.

**What would fix it.** Add to the revision: retain or replace the 2026-12-17 host-stack-in-arena design; define generated function signature (`base` + typed guest params), local/address-taken materialization, dynamic alloca, LEA/ESP/EBP constraints, and how manual functions/shims/callbacks share the base and arena stack. P0 must count address-taken locals/LEA/frame/dynamic-stack functions in the closure.

### F9 — High: EH/SEH, varargs/callbacks, TLS/threads/atomics, and startup/CRT are unmeasured/deferred; their denominator treatment is undefined

**Confirmed data/decisions; scope gap is inference.**

- Old census/design: 817 EH functions (707 standard + 110 `__EH_prolog3*`), 544 FuncInfo, 39 SEH4 frames (`03-instruction-codegen.md:51`; `02-function-abi.md:155`).
- Guest varargs: 622 call sites (6 guest-custom 252 + `_sprintf_s` 365 + `_printf` 5), plus 68 `wsprintfA` host-varargs points (`02-function-abi.md:141-142,151`; `decisions.md:26` D14). The new target says “typed C++ calls” but never says how `wsprintfA` host `...` or guest `arg_area`/`va_list` fit; those are not “arbitrary argument” FFI but require an explicit policy.
- Threads/TLS: `decisions.md:16,24` (D4/D12) says true threads (DirectSound + WinMM); the old plan at `:55` says “target program has only one simple thread (this round premise)”. The new plan says nothing. `__declspec(thread)`/`fs:`/TLS, atomics, and shim thread entry must be counted or explicitly deferred.
- The plan defers full host EH/SEH and says it is not the default budget (`revision:29,104`; audit `:38,143`). That is reasonable, but then functions with EH/SEH must be classified as manual or excluded by a pinned closure rule; they cannot silently disappear. Manual/deferred functions still need a typed ABI and a clear runtime behavior if they are not generated.
- Startup/CRT/WinMain: `IMPLEMENTATION_STATUS.md:15-16` says WinMain is still not generated/executed and 01/10/11 startup chain is incomplete; the plan P4 defers startup/CRT/EH/shims. If the target closure includes the startup chain, the 90–95% metric includes those functions; if it excludes them, the plan must say so and not claim runnable 90–95% closure.

**What would fix it.** P0 must count EH/SEH, varargs/callbacks, threads/TLS/atomics, and startup/CRT functions in the pinned closure; define which categories are automatic, manual, or out of the pinned closure; define acceptance and runtime fail-closed behavior for classes that are deferred. Carry D4/D12/D14 as explicit decisions or state their supersession. Add a test/known-path plan for “no silent no-op” on omitted classes.

### F10 — Medium: P0/spike ordering, P0 duration, and the replacement-estimate section are not yet coherent enough

**Confirmed by reading.**

- User target / next step: P0 corpus coverage census first.
- Audit `:140-145` says “第 0 天先做 P0 覆盖清点 (1–2 天)” and then “先做 2–3 天的 spike ... 再按 P0 清点决定”.
- Revision `:118-126` table says P0 1–2 days, P1 “先做 2–3 天 spike; 通过后按清点估”; P2/P3 “P0 后估”; P4 separately.
- The same revision `:29-31` says no complete coverage needed, but P0 is supposed to measure the target; and `:130-133` says no new estimate until P0.

On the old estimates: the **disclaimers themselves are coherent and should be kept**. Audit `:134-145` and revision `:130-133` explicitly retire the 25–40 (x86-AOT reuse) figure and treat 40–70/60–90 as near-complete-semantics references, not the 90–95% budget; audit `:137` also notes the old 03 design’s 30–55 as a near-complete compiler estimate. The revision omits the 30–55 mention, but that is a completeness gap, not a contradiction. The user’s instruction that these old numbers are near-complete references is correctly reflected. What is missing is a **replacement estimate protocol**: the text gives pre-P0 numbers (P0 1–2 days, spike 2–3 days) and says no new estimate until P0, but does not list the minimum data/spike needed before any new estimate (see §5 below), nor what happens if P0 shows the manual budget is exceeded.

The ordering is ambiguous: P0 first or spike first? The spike’s goal (“one complete simple function”, `revision:125`) is too weak to validate the hard parts (typed indirect dispatch, address/LEA/arena stack, x87/fenv, EH/manual boundary), so it may pass without checking the things that determine feasibility. Also, 1–2 days is only plausible for a coarse summary from existing docs/artifacts; a proper per-function closure census with hard-category intersections and a manual-candidate list is a larger measurement.

**What would fix it.** Make P0 the sole next step; move the spike after P0; define P0’s deliverables (see §5) and a stop/go; state 1–2 days as a timebox for a legacy-data summary only, not for the full measurement; require the spike to cover representative cases selected from P0, not only a “simple function”; add a single table of retired estimates (25–40 x86 reuse; 30–55 complete compiler; 40–70/60–90 near-complete) with reasons and no-budget status; and define the minimum data/spike before a new estimate (closure/metric, per-function census, hard-category intersections, manual candidate list, representative spike, reuse/shim survey). Only estimate after both.

### F11 — Medium: internal doc/terminology/policy inconsistencies and stale labels

**Confirmed by reading.**

- **“二审” vs “三审”**: `2026-12-21-lift-technical-plan-revision.md:3` calls the audit “二审”, while the audit title/header (`2026-12-21-lift-plan-audit.md:1,5`) says 三审. Stale label; fix the reference.
- **“低层 C++ 语义” vs “真 C++ 语义”**: revision `:10` says “产物是低层 C++ 语义的 C++ 源码”, while the title and audit use “真 C++ 语义”. “Low-level C++” is exactly the old accepted shape and is easy to misread as allowing low-level register/flag wrappers. Define “true C++ semantic” and replace/qualify.
- **Call-arg attribution exclusion vs ABI detection**: revision `:101` excludes `call-arg 语义归属`, `early-push/this-setup/local-address 语义归属`; revision `:47,69-77` requires call-site ABI detection and address/stack analysis. See F3; distinguish mechanical layout analysis from target/object semantics.
- **No new infrastructure vs necessary new pieces**: revision `:105` says no new pass/ledger/coverage/diagnostics/module-data/registry/ActionKind infrastructure; but P0 needs a census, the target needs a new emitter, and manual functions need a static list. State the intended scope: “no generic/stateful pipeline/ledger/registry; minimal emitter, P0 measurement, and static manual list are allowed.”
- **Open questions already settled by the target**: audit `:149`, revision `:137` still ask whether to use `age-engine`; the target now says to replace age-engine’s generated code and not reuse the emulator-lift AOT. Remove/reframe as confirmation only if still genuinely open. Also audit `:150`, revision `:138` ask to confirm the hard constraints; the target states them.
- **AGENTS policy is stale for the new target**: `AGENTS.md:228` says `apps/emulator-lift` is the only maintained implementation; `:241` says the only product arm is emulator-lift AOT; `:306-307` and `:332-338` prohibit native override/third semantic implementation; `:319` requires explicit x87/FP deviations. The new target switches the maintained lift to age-engine (or at least makes it the true-C++; source of generated code) and introduces manual C++ functions. This needs an explicit AGENTS update on `main` (or a statement that the old AOT rule is scoped to emulator-lift), not just uncommitted docs.
- **Truth pointers**: `apps/age-engine/IMPLEMENTATION_STATUS.md:3` still says the design truth is `docs/05-redesign/2026-12-17-lift-module-design/`; `apps/age-engine/README.md:8-13` lists the old module design and the new revision; the old design headers say they must be re-reviewed. Make the 2026-12-21 revision the current scope truth and mark the old design as historical/background. The old docs are internally mixed (e.g., `03-instruction-codegen.md:14` says “no guest register file” while its value model/example at `:260-285,294` uses `v_r_eax` and `f_cf`), so relying on the old design without the new scope is dangerous.
- **Working-tree truth gap**: the 2026-12-21 docs are untracked and the old docs’ disclaimers are uncommitted; a `dev` worktree or another agent will not see them. Commit on `main` and sync before P0/implementation; record the doc commit in the audit baseline.
- **README status placement**: the modified `apps/age-engine/README.md:3-6` states current implementation/status (“当前实现仍...”) in a README. AGENTS §10 says README is for invariants/maps/how-to, status belongs in `IMPLEMENTATION_STATUS.md` or dated audit docs. Move the status sentence; keep scope/target pointers in README.

### F12 — Medium: code reuse/migration is not specified; current tests encode the wrong semantics; salvage vs incompatible parts need an explicit inventory

**Confirmed by reading current code/tests.**

The audit correctly identifies the current output as x86-level (`2026-12-21-lift-plan-audit.md:50-67`; I confirmed the cited tests/source), but the plan does not say what is retained beyond “decoder/instruction facts/ABI/analysis”. Evidence:

- `apps/age-engine/src/codegen/out_model.h:78-93`: `VarKind` includes `GuestReg`, `Flag`, `SavedSlot`, `LocalSlot`; `FlagSlot` is `Cf/Zf/Sf/Of`, and the comment says `flag` selects `f_cf/f_zf/f_sf/f_of`.
- `apps/age-engine/src/codegen/action_lowering.cpp:507,525,654,1008,1866`: frequent `out::guest_reg_var(...)` in lowering; `action_cpp_lowering.cpp:127`: `CallDirect requires r_eax in local_registers`.
- `apps/age-engine/tests/m1b_lowering_probe.cpp:1859-1878`: expected `u32 r_eax`, `u32 r_ecx`, `bool f_of`, `if (f_of) goto`; `:1910-1920`: `r_ecx = a0; r_eax = mem::rd32(base, r_ecx);`; `:1947-1950`: typed direct call `lift_fn_1_...(base, r_eax, r_ecx)`.
- `apps/age-engine/tests/m1b_regression_probe.cpp:1049-1116`: explicit checks for `f_cf`, `f_zf`, `f_sf`, `f_of` and `if (f_cf) goto` / `if ((f_sf != f_of)) goto`.
- `apps/age-engine/README.md:40`: “guest 值寄存器建模为函数内局部; ... 仅物化被 CFG 消费的 flags”.
- Current emitter support is narrow: `apps/age-engine/src/codegen/function_validation.cpp:191-198` (the current emitter cannot lower body pushes, 16-bit test, ESP/EBP refs, LEA/FS, RMW/non-local writes except one 32-bit store, absolute/indexed frame reads); `:246-260,300-339` list LEA/fs0/16-bit test/RMW/non-local store rejections. The coverage artifact confirms broad failure on basic forms (F5). `src/fp` does not exist (despite the module table at `README.md:58`); `src/fault`/`src/rtti` are also absent; `src/eh` is primarily recognition/plan data, not full runtime.

**Salvageable (needs explicit confirmation, not assumed):**

- Zydis decoder boundary and instruction facts/classification where they are semantics-based, not output-model-based.
- `src/abi` canonical model/function table/extent/function discovery as a foundation, but **not** as a complete typed ABI solution: `apps/age-engine/README.md:127-146` says the model lacks `Confidence`/`ParamSource`/`Evidence`, varargs/sret/independent fastcall tags, and generic inference outputs body-only `cdecl`/`I32`/`EAX`/`this_unused`. The target needs more ABI cases (thiscall/this, 64-bit/FP returns, sret, varargs, callbacks, fastcall/usercall).
- `Diagnostic`, function extent/identity, base-first memory helpers, and possibly the C++ AST/writer and direct typed-call shape (test `:1947-1950` shows the direct call is already a typed host call; the values are wrong-level only). The audit blanket-lists the output model as wrong; decide whether the *writer/AST* can be reused while `GuestReg`/`Flag` and lowering are removed.
- Some shim catalog/registry data; see F6 for the adaptation caveat.

**Incompatible / should be removed or rebuilt:**

- Action IR + P1/P4/P3/A1/P5/P6/P7 + `ActionLowerer` pipeline and its 34 `action_*`/pass files; the audit says not to patch it (`audit:47,100-102,126`).
- Guest register / flag output model (`GuestReg`, `Flag`, `f_*`), saved guest stack slots, and lowering that assigns `guest_reg_var`.
- Static vtable/target/call-plan semantic attribution if the new target forbids static target resolution; direct IAT/direct typed calls are a separate matter.
- Tests that assert `r_eax`/`f_cf`/`f_of` output; they are old-level gates, not target tests. The plan must say they will be rewritten/deleted/migrated, or they will either fail the new emitter or continue to legitimize the wrong shape. (AGENTS §16/§18 make tests a regression tool, not an automatic gate, but the migration still needs an inventory.)

**Current state confirms** the audit’s central claim: the existing generated C++ is an x86-state translation. It does **not** confirm that the current analyzer/ABI/function facts are close to the target; the coverage and validation code show the opposite for broad instruction support. The plan’s “keep ABI/analysis/instruction facts” should be a file-by-file reuse evaluation, not a blanket “keep”.

### F13 — Medium/Low: docs provenance and observability (working tree, commands, stale snapshots, measurement artifacts)

- The 2026-12-21 docs are **uncommitted**; the audit baseline says `main @ 6a889a40` but the reviewed docs are not in that commit. A future `dev` worktree/agent will not see the target. Commit on `main` and sync before P0 (per AGENTS §14).
- AGENTS §10 (`AGENTS.md:211-214`) requires observations to carry commands/readings; the audit has many counts (source files/lines, test files/lines, coverage/probe results) without a stated command or with local `.tmp` evidence. Some local evidence paths are untracked and not available in a fresh worktree (`coverage_probe` source removed; `.tmp/redesign-verify` absent). In particular, P0’s claim “use existing data” is exactly the kind of claim that needs a reproducible command. The report should either include commands/inputs/outputs or label old numbers as prior observations.
- `apps/age-engine/out/coverage/closure-coverage.json` is a generated, gitignored artifact from a deleted probe; it is useful evidence of the old pipeline but must not be cited as a current P0 dataset without provenance. Its old-pipeline numbers are not comparable to the new true-C++ emitter.
- Minor: `apps/age-engine/README.md` still contains the full old Action IR/pass pipeline description (`:149-186`) with only a preface disclaimer; `IMPLEMENTATION_STATUS.md:3` still points to the old design as truth. Prefer a dated historical section/link and keep current expectations in the new plan/status. This is a documentation-debt/misleading risk, not a semantic contradiction.
- I could not reproduce the audit’s exact test-source line count; `tests` has 85 files (file count matches), but my line-count methods differ. Treat the line snapshot as an audit reading, not a durable fact.

---

## Open questions for the user

1. **What is the target closure for the 90–95% metric?** The only in-repo closure is `apps/emulator-lift/aot/closure.txt` (1332 component roots, not a proven function set). Should P0 use it (converted/tagged to owning functions), or derive a new execution/function closure from PE entry/exports/call targets/address-taken/callbacks? Include startup/CRT/EH functions? AGE only, or AGERC too? How are EH chunks/funclets/handlers/mid-entry roots counted? Unit = function EA or root EA?
2. **Is the 90–95% metric `Auto/N` with `N` over all functions in that pinned closure, including startup/CRT/EH functions?** What if P0 shows manual candidates exceed 10%? Is the target re-decided, the closure narrowed, or automatic support expanded? Is a partially manual function counted as Manual (expected) or is a third “partial” status allowed?
3. **What exactly does “true C++ semantics” mean for FP and platform?** Do the old decisions D1 (win x64 + macOS arm64), D6 (no oracle), D9 (UB choices), D11 (x87→double), D12/D14 (true threads; `_sprintf_s`/`_printf` varargs), etc. remain in force? Is x87→double/default-fenv an accepted deviation, or must x87/SSE rounding be bit-exact? May helpers use host FENV/MXCSR internally? Which platforms are in scope?
4. **Is host stack in arena still the mechanism?** If yes, is the 2026-12-17 §1.3 design retained (4G-aligned arena stack, address-taken locals materialized)? Do generated functions keep the current `base` first parameter (`uint8_t*`), and do manual functions use the same signature? How are LEA/ESP/EBP/alloca/callbacks handled?
5. **May automatic code infer call-site ABI mechanically** (which stack/register values are args, `this`, return width, varargs/arg-area, cleanup) **without resolving target/object/type?** If not, typed direct/indirect calls cannot be generated for most call sites. May we use a build-time typed function-address table/typed per-signature dispatch (not an ABI-tagged arbitrary-arg invoker)? What is allowed in a “manual vtable”? How are IAT direct calls, `GetProcAddress` results, callbacks, and call-returned function pointers represented?
6. **What is the manual-function policy/mechanism?** Static build-time list (`EA`, symbol, same typed declaration, reason, evidence) approved by user, linked into the same typed function table, no runtime EA branch/registry? Does this require amending AGENTS §11/§12 (emu-lift is the only maintained implementation/only product arm) and §12.5/§12.8 (no native override/third semantic source)? How are manual vtables/ABI descriptors/host varargs counted against the 5–10%?
7. **How do varargs/callbacks fit the typed model?** `wsprintfA` host C++ `...` (68 points) and guest varargs (`_sprintf_s`/`_printf` 622 call sites via `g32 arg_area`/`va_list`) were explicit old decisions; does the new target retain them? Are host C++ varargs allowed under “typed C++ call”? How are guest callback function pointers typed?
8. **Which deferred classes count where?** EH/SEH, threads/TLS/atomics, shims/CRT/startup, 64-bit/FP-return ABIs, `alloca`/varargs: should each be auto, manual, or outside the pinned closure? If deferred, what happens at runtime when a generated function reaches one (fail loud/trap)? Will the manual list count them?
9. **May P0 use a one-off read-only census script/probe** (not product infrastructure, not a new pass/ledger/coverage product) against existing decoder/analyzer? Or must P0 use only already-available artifacts? If only existing artifacts, what is the fallback given that the 2026-12-17 raw census scripts and coverage probe are absent? May P0 temporarily reuse the deleted coverage probe’s source (or equivalent) without reviving coverage infrastructure as a product?
10. **What is the acceptance/shape gate?** Is Auto = compiles + all instructions lowered + no forbidden guest register/EFLAGS/FENV/x87/SSE state + typed calls + passes known-path smoke? How do we verify “no guest state” semantically rather than by name? Which current tests are migrated/deleted (e.g., tests expecting `r_eax`, `f_cf`)?
11. **Is `apps/age-engine` now the maintained lift implementation**, and is `apps/emulator-lift` frozen/background-only? If yes, AGENTS §11/§12 and the plan’s “待确认” must be updated; if no, the target/carrier is ambiguous.
12. **What is the P0 output expected for the 90–95% decision?** Should P0 include a go/no-go recommendation and a candidate manual list, or only counts? Should it also produce a reuse matrix and shim-adaptation survey?

---

## Concrete proposed doc edits

Ordered by priority; no edits were made by this review.

1. **`docs/05-redesign/2026-12-21-lift-technical-plan-revision.md` §0/§0.1 (`:8-32`)** — replace “低层 C++ 语义” with “真 C++ 语义” and define it (C++ abstract-machine values/expressions/control flow/calls; no guest register/EFLAGS/FENV/x87/SSE state). State inherited decisions: D1 platforms, D6 no oracle/known-path acceptance, D9/D11 FP deviations, D4/D12 threads, D14 varargs, or explicitly supersede them. Add the target closure and metric definitions below. Remove or qualify the implicit “most instructions trivial / only a few points” expectation (in audit `:27`) and set it as a P0 hypothesis.
2. **Same file §0.1 (`:27-28`)** — add the exact metric formula:
   - `N` = fixed, hashed target closure of guest functions (unit defined).
   - Every function has status **Auto**, **Manual**, or **Fail**; `Auto+Manual+Fail = N`; no deferred/unmeasured bucket.
   - **Auto**: generated entirely by the true-C++ emitter, compiles/links, every instruction lowered, no manual lines, passes static shape gate.
   - **Manual**: approved static-list entry with same typed ABI/declaration/symbol; counted in `Manual`; not hidden.
   - **Fail**: anything else; completion requires `Fail=0`, `Manual ≤ 10% of N`, `Auto ≥ 90% of N` (target band 90–95%).
   - Instruction-level: define whether the denominator is all instructions in `N` (recommended) or `Auto`; do not use “inside Auto functions” if Auto is whole-function.
   - State that coverage is a generation metric, not semantic equivalence; acceptance also needs static shape + known-path smoke.
3. **Same file §2.2/§2.5/§3 (`:69-77,90-94,101,105`)** — add a typed dynamic-dispatch contract: allowed mechanical call-site ABI/layout inference; no target/object/type resolution required; IAT/direct typed calls kept; unresolved indirect sites use a build-time typed dispatch/function-address table or manual typed vtable; fail closed if signature underdetermined; no FFI/ABI-tagged arbitrary-arg dispatcher. Reword `:101` “call-arg 语义归属” to distinguish mechanical layout from semantic target attribution. Define manual list as a **static build-time reviewed list** with same declaration/table, no runtime branch/registry; define how duplicate/missing/manual entries are checked; count manual tables/descriptors separately.
4. **Same file §2.2/§2.4/§2.3 (`:69-88`)** — add varargs/callback policy (host C++ `...` for `wsprintfA`, guest `arg_area`/`va_list` for `_sprintf_s`/`_printf`, typed guest callbacks), FP/fenv policy and platform matrix, and host-stack/base signature contract. Add a reuse matrix and shim-adaptation survey; replace “copy shim body/runtime” with “copy only after per-API adaptation survey” and state that emulator-lift `X86` guest state is not allowed to enter generated values/public ABI.
5. **Same file §5 (`:116-133`)** — make P0 the sole next step; move the spike after P0; define P0 deliverables/go-no-go (see §5 of this report); state 1–2 days is only for a legacy-data summary; require P0 to include hard-category intersections and manual candidates; add stop rule if manual candidates >10%; move the “2–3 day spike” to a representative-case spike after P0; no new estimate before P0 + spike.
6. **Same file §3 (`:96-105`)** — clarify “no new pass/ledger/coverage/diagnostics/module-data/registry/ActionKind infra”: no new generic/stateful pipeline; the minimal true-C++ emitter, its AST/output, one-off P0 read-only measurement, and a static manual list are allowed. Otherwise the plan contradicts its own required work.
7. **`docs/05-redesign/2026-12-21-lift-plan-audit.md` §0.1/§4 (`:29-38,134-145`)** — replace “用现有 manifest/closure/instruction census” with explicit paths and provenance; state that the only current closure is the old AOT component-root closure and the coverage JSON’s producer was removed; label old numbers legacy; add the metric definition; fix “二审” references; add the current instruction-support narrowness and the reuse/migration inventory; add the closure-soundness caveat (roots are not proven functions; mid-entry/ownership).
8. **Same audit §2.2/§3 (`:98-132`)** — distinguish salvageable vs incompatible code (F12), and add explicit test migration (tests expecting `r_eax`/`f_cf` are not target tests). Add typed indirect-dispatch/knowledge gap (F3), manual-list/AGENTS conflict (F4), and shrink the “few points” claim to a P0 hypothesis.
9. **`apps/age-engine/README.md` (`:3-13,40,149-186`)** — make the 2026-12-21 revision the current scope truth; mark the old 01–12 pipeline/module description as historical/background; move “当前实现仍...” status to `IMPLEMENTATION_STATUS.md`; keep “base first param/no global base/mem helper” as current contract explicit, not only in the old section. Update links after committing the docs.
10. **`apps/age-engine/IMPLEMENTATION_STATUS.md` (`:3-6,15-17`)** — change “设计真源 = lift-module-design” to current plan/audit as scope truth and old design as background; keep current implementation status only; point to P0 output when it exists; note closure/coverage limitations.
11. **`AGENTS.md` §11/§12 (`:228,241,306-307,332-338`)** — if the user confirms `apps/age-engine` is the maintained true-C++ lift and manual functions are sanctioned: update the “only maintained implementation/product arm” statements, scope the old no-native-override/native-override ban to `apps/emulator-lift`, and add the static build-time manual list policy (same typed ABI/function table, reviewed, capped, no runtime override). Do this on `main` only per AGENTS §14. If not confirmed, do not present age-engine as the carrier in the new docs.
12. **`docs/05-redesign/2026-12-17-lift-module-design/README.md` / `03-instruction-codegen.md` / `2026-12-17-lift-technical-plan.md`** — keep the new disclaimers; consider marking conflicting sections explicitly (old plan §1.4 SSA guest registers and per-thread FP/fenv §1.7/low-level flags §1.8: `2026-12-17-lift-technical-plan.md:50-55,82-102`; `03-instruction-codegen.md` SSA/flags/Pass A/B and the `v_r_eax`/`f_cf` example at `:260-285,294`) as “historical / not the current target”. Do not let `03`’s “no guest register file” summary and its `v_r_eax` example be read as a target contract.
13. **Commit/sync** — commit the 2026-12-21 docs on `main` (after user review) and fast-forward/sync `dev` (AGENTS §14) before P0; record the docs commit in the P0 baseline. Do not use untracked docs as the only policy source.
14. **Add a P0 report template** (tracked or in the audit) with exact columns/fields from §5 below, so the measurement is reproducible and not a one-off chat claim.

---

## Minimal P0 measurement spec (recommended)

P0 is a read-only measurement, not implementation, and should not create a product pass/ledger/registry. It may require a one-off census script/probe; that point needs user approval (see open question 9). Output should be a dated report with input hashes and commands, plus a machine-readable table (in `.tmp` or a tracked audit artifact if the user wants it kept).

### Preconditions

1. **Target closure definition approved**: module scope; unit (function EA, including kind/ranges); inclusion rules for entry/exports/call targets/address-taken/callbacks, startup/CRT, EH functions, EH chunks/funclets/handlers, mid-entry roots, thunks; exclude host shims/UTF; pin asset SHA-256 + closure SHA-256 + doc commit.
2. **Metric definition approved** (F2/proposed §4): Auto/Manual/Fail, N, Auto/N, Manual/N, instruction-level denominator, no deferred bucket.
3. **One-off census tool allowed**: read-only use of existing decoder/analyzer/function discovery/ABI facts; no product code changes; no new pipeline/ledger/registry; no full test/CTest requirement (AGENTS §18). If not allowed, scope P0 to a legacy-artifact summary and state it cannot decide 90–95%.

### Per-function records

For every function in the pinned closure:

- Identity/provenance: EA, module, function kind (normal / EH chunk / funclet / handler / thunk / mid-entry / non-callable), root tag, owner/range, whether address-taken / callback / export.
- **Instruction burden**: total instructions; counts by family (integer/bit/mul/div, memory/LEA, control flow, stack, string/rep, atomics/lock, system, decode failure); width/operand forms; current analyze/generate baseline result and first failure (`code`, `form`, `mnemonic`, `insn_ea`) if measured. Keep this separate from target-support classification.
- **ABI/call sites**: calling convention(s) and evidence; params/return (EAX, EDX:EAX, ST0/XMM, sret, this, fastcall/usercall); varargs/arg-area/cleanup; for each call: direct / IAT / vtable / mem-indirect / call-return / no-writer / unknown; call-site arg layout (adjacent/early/mixed), `this`/ECX, return use, varargs; whether a signature can be mechanically inferred **without** target resolution; flag all underdetermined signatures.
- **Flags/conditions**: cross-block/cross-call flag uses; `adc/sbb`, `setcc/cmov`, `pushfd/popfd`, `sahf`, `cmc`, flag-carrying `__CI*`-style chains; whether translation is direct C++ condition/value or manual.
- **FP/fenv**: x87/SSE/MMX instruction counts; `fldcw/fnstcw/fistp` patterns, 47-cast pairs/3-nearest/non-paired uses; dynamic rounding/control writes; `fnstsw`/comparisons; any MXCSR use; whether covered by the proposed helper surface.
- **Address/stack**: address-taken locals/params/this; LEA; frame kind (EBP/ESP/frameless/fuzzy/EH prologue); EBP+index/absolute/frame writes; dynamic `alloca`/stack probe; ESP/EBP writes; host-stack-in-arena requirement; `va_list`/varargs.
- **EH/SEH/startup**: EH metadata (FuncInfo/TryBlockMap/HandlerType, prologs, funclets, cleanup/catch); SEH4 frames; security cookie; startup/CRT/WinMain dependency; whether in closure.
- **Threads/TLS/atomics**: thread/TLS/FS/GS usage; atomic/lock/xchg; volatile; callbacks; shim thread entry.
- **Shim/runtime use**: imports/callbacks/function-pointer tables used; classify shim as pure/guest-state/callback/varargs for the adaptation survey; do not count host shims in the guest-function denominator.
- **Target classification**: Auto-candidate, Manual-candidate (reason), or Needs-auto-support (category); no function omitted. Mark manual candidates only after applying the agreed automatic support surface; do not let the current pipeline’s support gate define the target classification.

### Aggregates / decision outputs

- N; Auto/Manual/Needs-support counts; top manual-candidate reasons; hard-category function counts and overlaps (e.g., x87 ∩ EH ∩ indirect); instruction-level numerator/denominator; closure gap report (roots/functions not mapped; mid-entry/ownership suspects; functions not reachable/known); current-pipeline baseline separately.
- **Go/no-go**: if the closure is not sound, or manual candidates exceed the approved 10% after the agreed auto surface, stop and re-decide. Do not produce a new person-day estimate before this report; if the report says auto surface covers most hard categories, then estimate; otherwise present the trade-off.
- **Representative spike selection** for after P0: one simple direct-call/flags function, one memory/LEA/address-taken/frame function, one indirect/vtable typed-dispatch function, one x87/fenv/rounding function, one EH/SEH/manual-boundary function. The spike should inspect generated source for forbidden state, typed calls, and run a known path; it is not a full implementation.
- **Reuse matrix** (from F12/F6) and **shim survey** (from F6) as side outputs of P0/next step, because they determine the estimate and the 5–10% denominator treatment.

### P0 timebox

`1–2 days` is only plausible for a coarse summary of existing docs/artifacts. A proper closure definition + per-function census with the fields above + hard-category intersection + manual candidate list is a larger task; keep it a timeboxed read-only measurement and do not claim a new implementation estimate until it is done. The recommendations in this section are not a new budget; they are the minimum data needed before a budget can be meaningful.

---

## What I verified vs did not verify

### Verified (read-only; current worktree)

- `git status`/`git log`/`git diff`: 2026-12-21 docs untracked; 6 tracked docs modified; HEAD `6a889a40`; no product/test files changed by this review.
- Current generated-code shape is x86-level: `out_model.h` `GuestReg`/`Flag`; `action_lowering.cpp` `guest_reg_var`; `action_cpp_lowering.cpp` `CallDirect requires r_eax`; tests expecting `r_eax`, `r_ecx`, `f_cf`, `f_zf`, `f_of`, `if (f_cf) goto`, `mem::rd32(base, r_ecx)`; README statement that guest registers are function locals and flags are materialized. This confirms the audit’s central observation, with the caveat that the tests are expectations/source, not a fresh build.
- Current age-engine source has no `src/fp`, `src/fault`, `src/rtti`; `src/codegen` 77 files/23,592 lines, Action IR/pass files present; current emitter support predicate rejects many common forms; coverage artifact reports 955/1332 analysis failures and basic first-failure forms.
- The only in-repo closure used by coverage is `apps/emulator-lift/aot/closure.txt` (1332 component roots, not proven functions); the coverage probe source was removed in `ccfd5f6e`; the JSON is in gitignored `out/`.
- The 2026-12-17 instruction census commands reference `.tmp/redesign-verify`, absent here; it is a whole-binary report, not a current per-function dataset.
- Emulator-lift shim interface and `X86` state are guest-register/EFLAGS/FPU/XMM/MXCSR/guest-stack/callback-stub coupled; shims take `(X86&, ShimCall&)`.
- `AGENTS.md` §11/§12 says emulator-lift is the only maintained implementation/product arm and bans native override/third semantic implementation; §12.6 requires explicit x87/FP deviations; §10 docs/status discipline.
- Old decisions D1/D4/D6/D9/D10/D11/D12/D14 and old plan §1.3/§1.4/§1.7/§1.8 conflicts are present as described; old design 03 example/values use `v_r_eax`/`f_cf` style model.
- ABI model limitations in `apps/age-engine/README.md:127-146` (no varargs/sret/fastcall evidence fields; body-only generic inference).

### Not verified / limitations

- No build, CTest, pnpm test/verify, mutation, or execution; no fresh generated-source output inspection from a built binary. The current-shape evidence is from source/tests/docs, not a run.
- No independent per-function closure census; no target-closure membership/ownership check; no hard-category intersection with the target closure; no manual-candidate count.
- I did not verify the correctness/semantics of the current or future generator; no oracle; no known-path run.
- I did not verify the old coverage JSON numbers beyond reading the artifact and the local report; its producer is gone, and the artifact is stale/test-fixture, not product.
- I did not verify platform helper availability (win x64 / macOS arm64), x87/SSE/fenv helper design, or shim adaptation effort.
- I did not verify the audit’s exact source/test line counts; the tests file count (85) matches, but line counts differ by counting method. Some `.tmp` evidence used by the audit is local/untracked and not stable.
- I did not modify or verify any product code, tests, truth docs, data, or requirements. I did not run any mutation or full test ritual (AGENTS §18).

## Methodology / date

- **Date/time**: 2026-12-21, Asia/Shanghai.
- **Review mode**: adversarial, read-only, subagent review; working tree `E:\Projects\amayui-re` (`main`, `6a889a40` plus uncommitted docs).
- **Inputs read**: `AGENTS.md`; `docs/05-redesign/2026-12-21-lift-plan-audit.md`; `docs/05-redesign/2026-12-21-lift-technical-plan-revision.md`; `docs/05-redesign/2026-12-17-lift-technical-plan.md`; `docs/05-redesign/2026-12-17-lift-module-design/02-function-abi.md`, `03-instruction-codegen.md`, `README.md`; `docs/05-redesign/2026-12-17-lift-verification/instruction-census.md`, `decisions.md`; `apps/age-engine/README.md`, `IMPLEMENTATION_STATUS.md`; selected `apps/age-engine/src/codegen` and `tests`; `apps/emulator-lift/aot/closure.txt`, `src/core/shims.h`, `src/core/x86.h`, `src/win32-shim/kernel32_process.cpp`; `apps/age-engine/out/coverage/closure-coverage.json`; local `.tmp/age-engine/winmain-evidence` reports as secondary evidence.
- **Commands**: read-only `git status/log/diff/ls-files`, `Get-ChildItem`, `Get-Content`, `Select-String`, `Test-Path`; no build/test commands.
- **Output**: this report only: `.tmp/lift-plan-review/report.md`.

### One-sentence recommendation

Commit the 2026-12-21 docs after making the closure/metric/manual-policy/typed-dispatch edits; then run P0 as a pinned, read-only, per-function census with an explicit go/no-go on the 5–10% manual budget, followed by a representative spike and only then a new estimate.
