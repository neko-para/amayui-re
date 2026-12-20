# Existing analysis techniques for the AGE x86 → C++ lift

**Status:** read-only research note, 2026-12-21  
**Scope:** ABI detection now; value/expression/flag analysis for later body generation.  
**Changes made:** this report only; no product code, tests, truth docs, requirements, corpus, or `AGENTS.md` were modified. No product build, CTest, pnpm test, or decompiler/analyzer execution was performed.

**Worktree note:** the working tree already contained other concurrent modifications in `apps/age-engine` when this note was written; this research did not create or alter them. Code observations below are a snapshot of the files read on 2026-12-21.

**Local inputs consulted (read-only):**

- [Current technical-plan revision](../../docs/05-redesign/2026-12-21-lift-technical-plan-revision.md)
- [Current plan audit](../../docs/05-redesign/2026-12-21-lift-plan-audit.md)
- [Function / ABI module design](../../docs/05-redesign/2026-12-17-lift-module-design/02-function-abi.md)
- [ABI-signature verification report](../../docs/05-redesign/2026-12-17-lift-verification/abi-signature.md)
- [age-engine ABI inference header](../../apps/age-engine/src/abi/abi_inference.h) and [AbiFacts header](../../apps/age-engine/src/codegen/abi_facts.h)

Shorthand used below: `[local ABI report]` means the linked ABI-signature verification report; `[age-engine ABI inference]` means `abi_inference.h`; `[age-engine AbiFacts]` means `abi_facts.h`.

## 0. Bottom line

1. **This is a mature technique area, not a from-scratch research problem.** CFG construction, stack-frame recovery, liveness, reaching definitions, SSA, def-use chains, interprocedural calling-convention inference, and idiom recognition are all standard decompiler/compiler analyses. Ghidra, IDA/Hex-Rays, Binary Ninja, angr, RetDec, Boomerang, Snowman and LLVM all contain versions of them.
2. **ABI detection needs only a small, well-understood subset.** For typed C++ calls, the essential facts are: function boundaries and CFG; stack/frame layout and argument-slot reads; read-before-write registers at entry; return-register writes; `ret`/`ret imm` and caller cleanup; call-site argument writes and return-use facts; and known prototypes for imports/CRT/callbacks. Full SSA, dominators, type reconstruction and decompiler-style variable merging are not required for this phase.
3. **Body generation needs more value/flag flow, but still not a general decompiler.** A function-local value graph (or a lightweight SSA form over registers/flags/abstract frame slots), def-use chains, flag liveness, expression propagation, and idiom recognition are useful. The host C++ compiler should still do the final SSA construction, register allocation and optimization; the analysis form must not leak into the emitted C++ as guest registers, EFLAGS or FENV state.
4. **Reuse the decoder, not a decompiler.** A full decompiler such as Ghidra or Hex-Rays is useful as an independent oracle or for studying algorithms, but its output is a source-like reconstruction with decompiler variables, types and machine-state assumptions. It is not a drop-in true-C++ semantic backend for this project.
5. **The main risks are at the boundaries, not in CFG/SSA theory:** compiler optimizations that hide argument setup or parameter use; indirect calls/vtables whose targets and types are deliberately not resolved; EH/SEH funclets and filters; x87 80-bit/rounding/fenv semantics; and the mismatch between guest x86 ABI and the two host ABIs. These should be handled by explicit evidence, typed contracts, conservative failure, and small manual typed tables where necessary.

The rest of this note surveys the tools, inventories the algorithms, and proposes a minimal path. The survey deliberately filters out work that does not serve the current goal: no general-purpose decompiler, no source-variable/type recovery, no static vtable target resolution, no FFI fallback.

## 1. Tool and library survey

### 1.1 Compact capability/licensing matrix

| Tool/library | Primary role | Relevant analysis capabilities | License / availability | Reuse verdict for this project |
|---|---|---|---|---|
| **Ghidra + P-code + decompiler** | Open-source SRE framework with a full decompiler | SLEIGH/P-code semantics; SSA; dataflow; HighVariable merging; stack/register parameter recovery; prototype models; auto-parameters; varargs; call-fixups | Apache-2.0; headless/DecompInterface; C++/Java codebase | Best open-source semantic reference and offline oracle. Do not replace the project's ABI facts with decompiler output. |
| **IDA / Hex-Rays** | Commercial disassembler/decompiler | Strong interactive variable/type recovery; custom `__usercall`/`__userpurge` storage; explicit call types for indirect calls; headless via idalib | Commercial; named/computer/floating; OEM for product embedding | Excellent oracle for hard functions. No open-source/redistributable reuse. |
| **Binary Ninja** | Commercial binary-analysis platform | LLIL, MLIL, HLIL; MLIL converts registers/memory to variables, adds types, call sites, dataflow and constants; SSA forms; APIs | Commercial (Free/Non-Commercial/Commercial/Ultimate); API source is open, engine licensed | Good independent oracle for variable/call-site inference. Not a free production component. |
| **RetDec** | Open-source LLVM-based decompiler | x86 32/64 lifting; LLVM IR; Capstone; library-signature removal; idioms; RTTI/vtable reconstruction; type recovery; C/Python-like output | MIT; component libraries; limited maintenance | Reusable for specific passes/ideas and as an oracle. Its LLVM IR pipeline is not this project's target IR. |
| **Boomerang** | Open-source decompiler, historically x86-32 | SSA-based decompilation; expression propagation; preservation analysis; type analysis; indirect-jump/call analysis | BSD-style; old codebase | Important theory reference (Van Emmerik). Not a modern production dependency. |
| **Snowman / SmartDec** | Native x86/x64/ARM decompiler | Recovers expressions, conditionals, loops, calls, locals and function boundaries; C/C++-like output | GPLv3 | Not suitable for direct open-source integration; possible research/oracle use only. |
| **angr** | Python binary-analysis framework | CFG, VSA, symbolic execution, decompiler; calling-convention inference; variable recovery; reaching definitions; SSA-like analyses | BSD-2-Clause; Python | Best offline oracle for ABI/calling-convention experiments. Too heavy and Python-oriented for the production build-time core. |
| **Miasm** | Python reverse-engineering framework | IR, block-level SSA, symbolic execution, expression simplification, limited C-type reconstruction | GPLv2 | Useful for experiments/idiom validation; GPL and Python make it unsuitable as a production dependency. |
| **LLVM / Clang** | Compiler infrastructure | SSA, dominators, dataflow frameworks; typed IR; constrained FP intrinsics; Windows EH IR; host ABI lowering | Apache-2.0 with LLVM exceptions | Use the host compiler and its intrinsics/ABI lowering. Do not make LLVM IR the primary product IR. |
| **Zydis** | x86/x64 decoder | Decode, operand/instruction metadata; no CFG, dataflow or ABI recovery | MIT | Good decoder; existing decoder already covers this role. Use only as a cross-check unless a coverage gap appears. |
| **Capstone** | Multi-architecture decoder | Decode, operands, implicit registers read/written, instruction groups | BSD | Same as Zydis: decoder/metadata only. Not a lifting or ABI analysis library. |

### 1.2 Ghidra, P-code and the decompiler

Ghidra is the most directly comparable open-source implementation. Its decompiler translates machine instructions into **P-code**, then into an SSA-based data-flow representation. It builds stack and register variables, merges varnodes into HighVariables, and uses **prototype models** to describe calling conventions, including incoming/outgoing storage, `this` and `__return_storage_ptr__` auto-parameters, unaffected/callee-saved locations, and "killed by call" locations [1][2]. Parameters and returns can be discovered from the prototype model when not annotated [2]. Variable arguments are a function property; call-fixups replace calls with p-code snippets for known helpers; structures are not auto-inferred [2].

What is relevant:

- **Good model for the project:** separate prototype description from machine storage; represent parameters by location/class/size; distinguish auto-parameters (`this`, hidden sret) from source-level parameters; treat caller/callee-saved and call-clobbered state explicitly.
- **Good proof that direct decompiler output is not the target:** Ghidra's output is a high-level C-like representation built from decompiler variables and types, not C++ source with no guest machine state. P-code still models registers, memory and flags [1].
- **Practical reuse:** run Ghidra headless (`DecompInterface`) as an independent oracle for function boundaries, prototypes and call sites, or mine its algorithm descriptions [7]. Embedding the whole decompiler into the build pipeline would be a much larger integration than the ABI-only problem. The decompiler's `this`/sret/convention concepts are more valuable than its rendered source.
- **License:** Apache-2.0 [6].

### 1.3 IDA / Hex-Rays

Hex-Rays is a commercial, closed-source decompiler with mature interactive variable/type recovery and strong handling of source-level C/C++ constructs. Its explicit call-type mechanism is directly relevant to this project's pain point: for indirect calls, the decompiler may not know the arguments and the user must set the call type, or use IDA's custom `__usercall`/`__userpurge` conventions to express arbitrary register locations [11]. IDA also has a headless/library interface (idalib), but production embedding is licensed and commonly requires an OEM arrangement [12][13].

Reuse assessment: use IDA/Hex-Rays as an oracle for hard ABI cases and type questions, not as a source of product code. The existing corpus `.c` is useful as a low-weight hint, but it is exactly such a view, with known wrong labels; the project's own verification contains multiple examples of wrong return type, parameters and cleanup [local ABI report]. The project is right not to treat `.c` labels as ABI truth.

### 1.4 Binary Ninja

Binary Ninja exposes a multi-level IL family: Lifted IL/LLIL, MLIL, and HLIL, each with SSA forms [8]. MLIL is the most relevant level: the documentation says it translates registers and memory accesses into variables, associates types with variables, generates typed call sites (inferred and explicit), computes data flow, and propagates constants. HLIL adds higher-level control flow, dead-code and variable simplification passes [8]. This matches the conventional pipeline "machine state -> variables/types -> high-level C-like form."

Reuse assessment: useful as an independent oracle for call-site/argument/variable recovery, and a reference for staging analyses. It is commercial; its API is open source but the engine is not a free embeddable library [9][10]. Its HLIL is a presentation view, not a semantic specification.

### 1.5 RetDec

RetDec is an open-source, LLVM-based decompiler. It supports x86-32/x86-64, lifts through Capstone into LLVM IR, uses LLVM analyses/optimizations, and includes signature-based library removal, idiom reconstruction, RTTI/vtable recognition, type recovery and C/Python-like output [14]. It is MIT-licensed and its components are available as CMake libraries [14][15].

Reuse assessment: good source of ideas and an independent oracle, especially for idiom recognition and library/signature handling. It is not a drop-in fit for a true-C++-semantics emitter: LLVM IR is an SSA compiler IR that still models machine state and is optimized with LLVM assumptions, not the target source-level interface. The project would have to convert that IR into no-register/no-flags C++ and would inherit LLVM's lowering model. RetDec is also in limited maintenance [14]. Use it as a validation/reference path, not the production core.

### 1.6 Boomerang

Boomerang is an open-source decompiler, historically focused on x86-32 and emitting C [16]. Its license is BSD-style [17]. Its importance here is the SSA-for-decompilation literature: Van Emmerik's thesis describes SSA as the basis for expression propagation, preservation analysis, type analysis and indirect-jump/indirect-call analysis [18]. Those are precisely the later-stage techniques that this project may want for body generation, but not the high-level type/struct reconstruction.

Reuse assessment: borrow the SSA-based analysis architecture and the notion of preservation analysis; do not treat its old codebase or its MSVC-EH behavior as production-ready. In the material reviewed here, it has no documented modern MSVC x86 C++ EH model.

### 1.7 Snowman / SmartDec

Snowman/SmartDec is a free native-code-to-C/C++ decompiler supporting x86, AMD64 and ARM, available as GUI, CLI, IDA plugin or library [19]. It is GPLv3 (SmartDec repository metadata) [20]. Its output is C/C++-like pseudocode; it is not an ABI-verification oracle. I found no documentation or evaluation here of MSVC x86 SEH/C++ EH correctness for it, so treat it as a generic pseudocode tool.

Reuse assessment: GPL restrictions and age make it unsuitable for direct integration. Could be used in research to compare expression/control-flow recovery, but it adds little over Ghidra/IDA/angr for the current ABI problem.

### 1.8 angr

angr is a Python binary-analysis framework with lifting, CFG/VSA, symbolic execution, data-dependency analysis and decompilation [21]. Its `CallingConventionAnalysis` documentation states that it combines two sources: at call sites, register/stack variables that are not alive after the call are considered arguments; in the function itself, registers/stack variables read without initialization are considered parameters; the two are synthesized [22]. Its `FactCollector` exposes `unused_args`, `extra_pop`, `retval_incidental` and an sret-style `retval_arg` [22]. Its variable recovery follows SSA, recovers register/stack variables heuristically, and explicitly notes that recovered variables are not guaranteed to match source variables [23].

Reuse assessment: the best readily available offline oracle for "what would another analysis infer about this function's calling convention?" Use it to generate independent hypotheses for sample functions, compare against the project's facts, and study edge cases such as unused arguments, sret-like returns, and caller cleanup. It is BSD-2-Clause [24]. It is less attractive as a production build-time dependency because of Python/runtime weight and because its calling-convention analysis is still heuristic.

### 1.9 Miasm

Miasm is a GPLv2 Python reverse-engineering framework: disassembly, IR semantics, JIT emulation, symbolic execution, expression simplification, and block-level SSA [25][26]. It has limited C-type reconstruction for simple expressions rather than a mature decompiler pipeline.

Reuse assessment: useful for symbolic/idiom experiments and for understanding how a Python framework models x86 state; GPL and Python make it a poor production dependency. It is not a shortcut around the ABI evidence problem.

### 1.10 LLVM / Clang

LLVM is compiler infrastructure, not a decompiler. Its LangRef defines SSA form and calling conventions for compiled target functions [28]. Its analysis infrastructure (dominance, dataflow, SSA construction, memory SSA) is mature, but using LLVM IR as the main product IR would be a detour: the project wants C++ source with no guest registers/EFLAGS/FENV, and would have to lower LLVM IR back to that source. LLVM's Windows EH documentation is valuable for understanding funclet-based SEH/C++ EH and why it differs from Itanium EH [29]. LLVM is licensed Apache-2.0 with LLVM exceptions [30].

Clang/host compilers still matter in two places:

- **Host ABI lowering:** the generated typed C++ functions are compiled by the host compiler; source signatures must map to host ABI, not guest ABI.
- **FP semantics:** LLVM constrained FP intrinsics illustrate the need for explicit rounding-mode/exception behavior [28]. In C++ source, the equivalent is usually a project soft helper or a compiler intrinsic with a fixed portable wrapper, not guest FENV state.

### 1.11 Zydis and Capstone

Zydis is a lightweight x86/x86-64 decoder with instruction/code-generation metadata, MIT-licensed [31]. Capstone is a multi-architecture disassembly framework with operand details and implicit-register read/write information, BSD-licensed [32]. Neither performs full instruction-semantic lifting, CFG construction, SSA, ABI inference, or stack-frame recovery.

Reuse assessment: a decoder is necessary and already exists in the project. Do not swap it out in this work. If a second opinion is needed, Zydis is the more x86-focused cross-check; Capstone is broader and simpler. The analysis gap is above the decoder.

## 2. Algorithm inventory

The table is deliberately ordered from "must-have now" to "later/overkill." "Now" means ABI-only prototype; "later" means body generation or later semantic work.

| Technique | What it computes | Why/when it matters here | Stage |
|---|---|---|---|
| **Decode + instruction semantics / IR normalization** | Instruction boundaries, operands, read/write effects, control-flow semantics | Everything else needs trustworthy effects. P-code is an example of normalized semantic IR [1]; angr provides lifting/IR as well [21]. The existing decoder/semantics should remain the single source. | Now |
| **CFG construction and function-boundary recovery** | Basic blocks, branch/fallthrough/switch edges, call fallthrough, return boundaries, reachable code | Needed to avoid decoding padding/data as code, to locate normal returns, and to run dataflow. Ghidra traces control flow from an entry; calls are treated as fallthrough [3]. EH handlers/funclets need separate treatment. | Now |
| **Dominators / postdominators / dominance frontiers** | Dominance relations and φ-node placement points; postdominance for exit/return reasoning | Required for a full SSA construction or control-dependence analysis. Not needed for ABI detection if using direct dataflow equations. Could become useful if body generation adopts a full SSA value graph. | Later / optional |
| **SSA construction** | Unique definition per value, φ nodes, explicit def-use edges | Standard for decompiler value flow and expression recovery [40][41]; Ghidra's Heritage pass is an implementation example [4]. Here it should be analysis-only, over scalar/abstract-frame values, not guest memory and not output. ABI detection can avoid it. Full memory SSA/HighVariable merging is overkill. | Later / optional |
| **Liveness analysis** | Which registers/values/flags are live at block boundaries and at calls | Essential for entry live-in parameters, callsite argument setup, return-value use, and flag liveness. This is the core of angr's calling-convention analysis [22]. | Now |
| **Reaching definitions** | Which definitions may/must reach a use | Essential for distinguishing entry stack arguments from locally defined stack slots and for callsite setup. TypeArmor uses use-def at callees and liveness at callsites [48]. | Now |
| **Def-use / use-def chains and expression propagation** | Which instruction defines each used value; how expressions compose | Needed for body generation (expressions, conditions, flags). Not needed for ABI beyond the underlying liveness/reaching-def facts. | Later |
| **Constant propagation / SCCP / value numbering** | Constants and equal values across paths; conditional constants | Useful for stack/frame offsets, thunk/tail-call simplification, jump-table bounds, and recognizing compiler idioms. Host compiler will repeat general optimization; do not build a full optimization pipeline. | Useful now / later |
| **Abstract interpretation / dataflow framework** | Least fixed point of monotone transfer functions over a lattice | The right way to model ESP/EBP offsets, definedness, and "must" facts with joins. Kildall and Cousot are foundational [44][45]. A small finite-height domain is sufficient. | Now |
| **Stack-frame / local recovery** | Frame base, prologue/epilogue, local/arg/saved slot classification, outgoing argument area, spills | Essential. Ghidra models stack locations relative to incoming SP and merges stack/register values [1][2]. The project must handle EBP, ESP, FPO, fuzzy-SP, EH prologues, alloca, and stack cookies. | Now (ABI slots), later (full locals) |
| **Calling-convention inference** | Which convention (or better: parameter locations/size/class, return, cleanup, varargs, sret) applies | Essential. Standard x86 conventions are compiler contracts, but labels are only shorthand for the actual storage/cleanup shape [33][34][35][36]. Combine machine evidence, known prototypes, and propagation; do not trust labels. | Now |
| **Parameter / return / varargs / sret recovery** | Actual argument reads, return writes/uses, hidden sret, `this`, variadic prefix | Essential for typed calls. Combine callee entry read-before-write and caller-provision evidence. angr's FactCollector is a useful example of explicit unused/extra/sret-style facts [22]. | Now |
| **Indirect control / jump-table / vtable analysis** | Local switch targets for intra-function computed jumps; runtime target for indirect calls; function-pointer/vtable types | Local jump tables are necessary for a correct CFG; Ghidra's JumpTable pass is an example [5]. Vtable/indirect-call targets are explicitly *not* to be statically resolved here; the call signature must come from a typed table/known contract or fail. Do not use target-signature matching to invent typed calls. | Jump tables now; indirect-call types are a typed-contract problem |
| **Type inference** | Source-level integer/pointer/struct/class types, composite layouts, subtyping constraints | Not required beyond ABI classes/sizes/widths. Retypd and the type-inference survey show that binary type recovery is a separate, heavyweight problem [46][47]. Host source types are C++-level choices, not needed for the ABI shape. | Overkill for this phase |
| **Idiom recognition** | Prologue/epilogue, alloca, EH/SEH, stack cookie, thunks, division helpers, x87 cast idioms, library patterns | Essential, but as structural patterns over IR/CFG, not per-EA checks. Ghidra call-fixups and RetDec idiom reconstruction are examples [2][14]. Recognition should emit C++/helper operations, not guest state. | Now for structure; later for numeric idioms |
| **x87 / FPU / SSE / fenv lowering** | Exact value, precision, rounding and FP-exception behavior; x87 stack and control word semantics | Essential for later body generation. x87 80-bit and rounding modes cannot be represented by host x87/`long double`. SoftFloat supports 80-bit, all rounding modes and exception flags [38]; C++/compiler constraints must not depend on FENV state. | Later, but design-recognizable now |
| **EH / SEH recognition and lowering** | Handler/funclet/chunk boundaries, try/catch/filter/cleanup, unwind semantics | Essential to exclude handlers from ABI detection and to avoid wrong CFG/SSA. Full EH-to-C++/soft semantics is a separate design. LLVM documents why Windows funclets/filters differ from Itanium landing pads [29]; x86 FuncInfo/registration details are covered by Skochinsky [52]. | Recognition now; semantics later |
| **Interprocedural call effects** | Argument setup, caller-saved clobbers, return values, memory side effects, summaries | Essential at the boundary. For unknown calls, assume conservative clobber/unknown effects; do not infer ABI from a single use. Direct call graph and known prototypes are enough initially. | Now (conservative), later (summaries) |

### 2.1 What these algorithms actually buy

- **CFG + stack abstraction** turn a byte stream into "this read is `[ebp+8]`, this write is a local, this call cleans 8 bytes."
- **Liveness** answers "which registers must have been supplied by the caller?" and "which return values are actually consumed?" It cannot by itself tell whether a slot was supplied by the caller or written locally on one path; that is why **reaching definitions** or definedness facts are needed.
- **SSA** makes def-use/expression propagation convenient, but it is not a requirement for ABI typing. Its hard part in binary code is memory: stack frames can be address-taken, calls can alias memory, and EH funclets can access parent locals. A "full" SSA over guest memory is much more work than the project needs. Keep SSA to scalar/abstract-frame values if used.
- **Type inference** is the least useful part for this project. The ABI only needs "4-byte integer/pointer, 8-byte integer, float, double, vector, aggregate of N bytes, sret, variadic block, this." Recovering original C++ struct/class types is both harder and unnecessary; host C++ types are a design choice at the typed-call boundary.
- **Idiom recognition** is where most of the practical value lies for MSVC x86: prologue/epilogue forms, EH prologues, security cookies, alloca, thunks, by-value aggregate copies, CRT helpers, x87 cast sequences. These are not high-level types; they are structural patterns that should be recognized from generic IR and fail closed when partial.

## 3. Recommendations

### 3.1 Essential for the ABI-only prototype

1. **Function/CFG facts plus EH quarantine.** Keep direct-call roots, exports, import thunks and direct-tail candidates. Do not treat vtable/indirect targets as new functions without independent evidence. Identify EH handlers, funclets and chunks early and exclude them from ordinary liveness/ABI inference. Keep normal-return sets separate from EH continuation returns.
2. **Stack/frame abstract interpretation.** Track ESP and EBP relative to entry; classify stack reads/writes as arguments, locals, saved registers, outgoing arguments, EH state or spills. Use "must" semantics: conflicting paths are unknown/failure, not a guessed frame. Handle EBP frames, frameless functions, FPO, fuzzy-SP, EH prologues, `alloca` and stack cookies. If the frame base is unknown, do not default to `[ebp+8]`.
3. **Entry and call-site dataflow.** At least:
   - GPR read-before-write at function entry (entry live-ins);
   - stack-slot reads before local writes (argument reads);
   - `ret`/`ret imm` on normal returns;
   - save/restore facts for callee-saved registers;
   - at calls: values provided in registers/stack, any immediate cleanup and separately eventual caller stack adjustments attributable to the call, and whether the return is consumed.
   Use liveness and/or reaching definitions to justify these facts. Do not infer a parameter from one read-only use or one `ret imm`.
4. **Constraint-based convention inference, not label guessing.** A convention label is only a shorthand. The actual signature is the tuple of parameter locations/classes/sizes, return class, cleanup, varargs and sret. Use known imports/exports/CRT/callbacks first, then body and call-site evidence. If several shapes remain possible, keep alternatives or fail; do not pick the most familiar label. This is the direction already present in the generic `AbiFacts → AbiEvidence → policy` structure and `infer_guest_abi` in the current code [age-engine ABI inference]. That separation is sound and matches Ghidra's prototype-model/auto-parameter separation and angr's caller+callee synthesis.
5. **Interprocedural corroboration.** A callee's inferred ABI must be compatible with the arguments actually provided at its direct callers, and a caller's use of a return register must be consistent with the callee's writes. Extra prepared/unused stack bytes are recorded explicitly rather than silently discarded. Run this to a fixed point over direct call edges. Do not use a single call site as the whole truth: the corpus has functions with multiple observed signatures, unused parameters, and return values whose use may be a caller-local coincidence [local ABI report].
6. **Indirect-call policy up front.** Because this project does not statically resolve vtable/function-pointer targets, an indirect call's signature cannot be validated against a target ABI. Define the policy now: signature must come from a typed table/known callback contract/local typed function pointer, otherwise it is unresolved and must fail or be approved manually. Do not use a "looks like N arguments" heuristic to create a typed call. TypeArmor-style many-to-many target matching is a CFI technique, not a license to guess a C++ call signature [48].
7. **Fail-closed diagnostics.** Every unresolved frame, parameter, return, cleanup, varargs or sret fact needs an EA/function/callsite diagnostic. The pipeline should not silently fall back to cdecl or to a generic `void*`/argument-block invoker; the current project explicitly forbids FFI/arbitrary-arg dispatch.

**Not needed for the ABI-only phase:** full SSA, dominator trees, type/struct inference, variable-name recovery, control-flow structuring, vtable/object reconstruction, points-to analysis, and a decompiler-style HighVariable model. These can be added later as analysis conveniences, not prerequisites.

### 3.2 Essential for body generation

1. **A local value graph for scalar values and flags.** The emitter must know which guest value each C++ expression consumes and which values are needed at block joins. In practice this means a function-local def-use graph; a lightweight SSA construction over GPRs, flags and abstract frame slots is a standard way to build it [40][41]. It is an analysis IR only. It must not be emitted as phi/register state; the host C++ compiler handles SSA/register allocation.
2. **Flag liveness and condition fusion.** EFLAGS is not an ABI detail: comparisons, `setcc`/`cmovcc`/`jcc`, `adc`/`sbb`, shifts, `mul/div` and FP comparisons all need value-level flag semantics. Compute only live bits and emit C++ conditions/values or portable helpers. Carry/overflow and `adc`/`sbb` chains become explicit C++ values (unsigned arithmetic, portable compiler intrinsics where available, or project helpers), not a retained EFLAGS register. This is the main reason flag dataflow is genuinely needed.
3. **Local storage classification, not source-variable recovery.** Non-address-taken stack slots can become C++ locals; address-taken slots, EH-visible locals and parameter blocks need arena/frame materialization. This is a storage decision, not an attempt to recover the original variable names or scopes.
4. **Guest memory as an opaque helper boundary.** Keep calls and memory operations as barriers; do not perform memory SSA, alias-based load/store forwarding, or reordering. Since the project requires guest memory helpers anyway, this simplifies analysis and avoids unsound optimizations across calls/EH.
5. **Idiom recognizers for recognized semantics.** Prologue/epilogue, x87 cast/rounding sequences, x87 comparisons, FP control-word idioms, string ops, atomics, alloca, GS cookie, EH prologues and helper calls. Recognize the whole cluster; do not interpret a fragment as an ordinary instruction. Ghidra call-fixups and RetDec idiom reconstruction are relevant precedents [2][14].
6. **Typed calls and typed dynamic dispatch.** Calls are ordinary C++ calls with a concrete signature. Function pointers/vtables use typed tables or typed function pointers; if the slot signature is not known, it is a manual typed-table entry or a build failure. No `void*` + argument list, no compiler-level varargs mismatch.
7. **FP semantics through pure helpers.** x87 80-bit values, rounding modes and FP exception behavior need a soft implementation or compiler intrinsic behind a portable helper. The emitted C++ must not read/write guest FENV/MXCSR/x87 control state. SoftFloat is a good starting point for values and exception flags, but its global mode/flags API must be wrapped in explicit-mode, value-returning helpers rather than exposed as project/global FENV state [38][39].

**Not needed for body generation:** source-level loop/if structuring (C++ `goto`/`switch` is acceptable), variable name/type/struct reconstruction, class/vtable/object recovery, function inlining, whole-program SSA, points-to analysis, and a full decompiler expression/type system.

### 3.3 Overkill for a corpus-limited translator

- **Full decompiler variable recovery:** HighVariable merging, speculative merging, source-scope reconstruction, and variable naming. These are useful for human readability but not for true semantic translation; host C++ compiler handles locals/SSA.
- **Full type inference / structure reconstruction:** Retypd-style subtyping or C++ class/RTTI reconstruction. The project only needs ABI classes and widths; source types are often not uniquely recoverable [46][47].
- **Memory SSA / alias analysis / points-to:** Address-taken stack locals and opaque guest memory make it expensive and unnecessary. Treat guest memory as helper-visible.
- **Control-flow structuring / goto elimination:** C++ allows labels/goto/switch. The target is semantic C++, not idiomatic source.
- **LLVM IR round-trip:** Adds a compiler IR that still models machine state and then requires a second decompilation to source. Use LLVM only as host compiler/intrinsic/semantic reference.
- **Machine-learning signature recovery:** Systems such as EKLAVYA report useful accuracy but are probabilistic and not fail-closed [51]. Typed calls cannot be built on a probability; use machine evidence + known contracts and fail if unresolved.
- **Full EH-to-C++ conversion before ABI work:** EH semantics is a separate, large design problem. ABI detection only needs to recognize/exclude EH regions and not misclassify funclets as normal functions.

### 3.4 Reuse vs implement

**Reuse:**

- Existing decoder/instruction semantics and the current `AbiFacts`/ABI inference separation. The current `abi_inference.h` already models generic constraints over interface evidence and records why an ABI is body-only inferred rather than confirmed. That is a good foundation. Add the missing corroboration facts rather than replacing it with a decompiler.
- Host C++ compiler for SSA, register allocation, optimization, host ABI lowering, and standard intrinsics. Do not try to duplicate those.
- A soft-float library (e.g. Berkeley SoftFloat) for x87 80-bit/rounding/exception semantics. Use its value operations, not its global FENV-like API exposed to guest code.
- Existing shim/runtime code where it provides semantic or platform behavior, but re-check its old ABI assumptions. The current project plan explicitly says the old x86 AOT register/dispatch model is not the new baseline.

**Borrow algorithms/concepts:**

- Ghidra's prototype-model vocabulary (auto-parameters, unaffected/killed-by-call, call-fixups) [1][2].
- angr's two-sided calling-convention synthesis and facts such as unused args, extra pop, sret-like return pointer, incidental return [22].
- TypeArmor's use-def at callees + liveness at callsites for argument inference [48].
- Van Emmerik's SSA-based decompilation work for later expression propagation, preservation/type analysis and indirect-control analysis [18].
- Cytron/Braun for SSA, Cooper for dominance, Wegman–Zadeck for conditional constant propagation, Kildall/Cousot for dataflow/abstract interpretation [40][41][42][43][44][45].

**Do not integrate as the production core:**

- Full Ghidra/IDA/Binary Ninja/RetDec/Boomerang decompilers.
- Python analysis frameworks in the build-time core.
- LLVM IR as the main product IR.
- Any tool that requires a general "recover source variables/types/structs" pass.

**Offline oracle use is encouraged:** Ghidra/angr/IDA/Binary Ninja can independently hypothesize calling conventions, argument counts, sret-like patterns and variable use for a sample of functions. Compare them against machine facts and record disagreements. This is more valuable than embedding them.

### 3.5 Risks specific to MSVC x86 and a 32-bit guest on x64/arm64 hosts

1. **Compiler optimization weakens liveness evidence.** Modern compilers can omit a register write if the value is already in that register, remove unused arguments, or make a callee not read a nominal parameter; the signature-recovery literature documents these ambiguities [49]. A dead argument can look absent; a callee-saved register can look like a parameter until save/restore is modeled. Use both caller and callee evidence, ranges (minimum consumed vs maximum prepared), known prototypes, and explicit conflict handling rather than a single-feature rule.
2. **Unused/extra stack arguments.** The callee may read fewer stack bytes than the caller pushes, or the caller may push an extra unused argument; the `.c` and `ret imm` may disagree. The corpus verification has concrete examples (e.g. a function documented with one parameter but four callers pushing 8 bytes, and a fastcall-labelled function whose caller cleans the stack) [local ABI report]. Keep "parameter count" and "stack argument bytes" separate.
3. **`ret imm` is evidence, not a contract.** EH catch/continuation code uses `ret`/`ret imm` with a different meaning, and functions can have both normal and EH returns. Only normal-return analysis should feed cleanup inference. The corpus has 14 mixed `ret`/`ret imm` functions, all EH-related [local ABI report].
4. **Return class ambiguity.** A caller's use of EDX after a call does not prove EDX:EAX return; EDX may be a caller-local value. A callee that writes EAX may still be void if the write is incidental. Use callee exit writes and caller consumption, and test both. The corpus has real `ST0` and `EDX:EAX` returns mislabelled by `.c`, plus caller uses of EDX that are not returns [local ABI report].
5. **MSVC x86 convention corner cases.**
   - `__thiscall` passes `this` in ECX and callee-cleans stack parameters; vararg member functions become `__cdecl` with `this` on the stack [34].
   - `__fastcall` passes the first two eligible DWORD-or-smaller args in ECX/EDX, but classes/structs go on the stack regardless of size; callee cleanup is normal for fastcall [35].
   - `__cdecl` is caller-cleanup and is the default; varargs need caller cleanup [36].
   - IDA's `__usercall`/`__userpurge` annotations describe custom register locations; treat them as hints and validate every location with liveness, not as facts [11].
   - Calling-convention labels can disagree with actual cleanup in optimized or hand-written code; the project's `.c`/machine conflicts show cleanup must be modeled independently [local ABI report].
6. **`this` vs first register argument.** For call shape and host typing, `this` in ECX has the same location as a first register parameter; the important distinction is whether ECX is actually read (`this_unused`) and whether a call site supplies it. Do not force a `this` interpretation solely from a vtable context when target resolution is out of scope. Record "ECX supplied/read/ignored" and resolve the semantic label later.
7. **sret and by-value aggregates.** MSVC x86 returns structures larger than 8 bytes via a hidden pointer in EAX, with caller-provided storage [33]. Guest sret is a 32-bit guest pointer, not host sret. The corpus has no confirmed sret instance but does have large by-value aggregate parameters whose `.c` is scalarized; keep sret in the model and treat "ordinary out-parameter returning its first argument" conservatively [local ABI report].
8. **Multi-signature functions, thunks, and callbacks.** One address can be called with different argument counts/types through casts or callbacks; adjustor/tail thunks can inherit or transform an ABI. Do not force a single signature per EA when the evidence says variants. Use explicit variants/overrides and fail if a direct call site cannot be typed. The corpus has `.c` function-pointer casts that conflict with definition signatures and lots of address-taken functions [local ABI report].
9. **Indirect calls/vtables.** Without target resolution, the target ABI is unknown. Vtable/function-pointer tables carry addresses, not signatures; a call site's apparent argument setup is only one side. This is the single most important place where "no static target resolution" and "typed calls" interact. Use typed tables/manual signatures or fail; do not infer a target's signature from its usage and silently assume correctness.
10. **EH/SEH funclets and filters.** EH handler/filter/cleanup code is not a normal function. LLVM's Windows EH documentation says funclets are regions of the parent function called with a special convention, variables live into or out of a funclet must not be allocated in registers, and SEH filters can run arbitrary code before cleanups [29]. Normal liveness/SSA across funclet edges is unsound. The x86 implementation adds FuncInfo/registration details [52]. Treat EH regions as a separate plan; do not let them contaminate normal ABI facts.
11. **x87 80-bit, rounding, and FP exceptions.** Host x86-64/arm64 do not provide guest x87 state. C++ `float`/`double` are not equivalent to x87 extended precision, x87 stack behavior, or dynamic rounding/control words. If the guest unmasks FP exceptions, they can alter control flow (SEH) or be observed through status; a value-only C++ expression cannot represent that. SoftFloat provides 80-bit, all IEEE rounding modes and exception flags [38], but its global mode variables must not become guest-visible FENV state. Recognize FP-control idioms and lower to pure helpers; if a rounding mode or FP exception behavior is dynamic/unrecognized, fail closed rather than silently use the host default. For the remaining host float/double operations, compile without fast-math/contraction and with strict FP behavior where the guest semantics require it; use helpers where C++ still does not guarantee the result [37].
12. **Host/guest ABI and layout differences.** Guest values are 32-bit guest addresses; host pointers are 64-bit. Host Win x64 and macOS arm64 differ in aggregate passing/returning, varargs and `va_list` [local ABI report, §1.6]. Never use host pointers, host `long`, host `long double`, or host by-value aggregate returns to stand in for guest ABI. Use fixed-width types, `g32` handles, explicit parameter/return buffers where required, and let the host compiler lower the resulting typed C++ signatures consistently on both targets.
13. **C++ undefined behavior vs x86 semantics.** Signed overflow, out-of-range float-to-int conversion, some shifts and division overflow are C++ UB even where x86 defines a value/fault. The emitter must use unsigned/explicit arithmetic and helpers; do not let host optimization exploit UB. Guest memory access is through helpers; guest stack/frame addresses are values, not host addresses.
14. **Dynamic stack/alloca/fuzzy-SP.** EBP/ESP-relative offsets can become unknown after `alloca`, dynamic stack changes, EH prologue setup, or fuzzy-SP. A static frame abstraction must reject or explicitly handle these; do not fall back to `[ebp+8]` or assume a fixed frame when the stack shape is unknown.
15. **Varargs lowering and detection.** MSVC x86 varargs use the cdecl stack layout and caller cleanup [36]; `va_list` is a pointer into that argument block [local ABI report]. The host's `...`/`va_list` representation differs and guest varargs cannot be passed as host `...`; only host-owned shim entries are the exception. Detect guest varargs from known CRT/custom prototypes and `va_start`/format-call patterns, not merely from a caller pushing several slots; fail if the varargs contract is unknown. This is also why a generic FFI/argument-block fallback is not acceptable.
16. **Scale and over-analysis.** Whole-program SSA, points-to, or type inference over ~5,500 functions is unnecessary and expensive. Per-function dataflow is cheap; interprocedural propagation should use small summaries and direct call edges. Do not turn the ABI pass into a whole-program compiler.

### 3.6 Cross-boundary caveats (calls, EH, indirect control)

- **Cross-call:** A call uses argument registers/stack slots and defines return registers plus caller-saved clobbers; known callee summaries may refine clobbers. Caller-saved values must not be propagated across the call unless the callee is known to preserve them. A caller's guest local values surviving a call is a property of the generated C++ (host locals), not evidence that the guest callee preserved the physical register. At the same time, the ABI pass should still record callee-saved save/restore because it distinguishes parameters from temporaries and is part of guest compatibility.
- **Cross-EH:** Unwind edges do not obey normal call/return liveness. EH funclets access parent locals through the frame pointer, not through normal registers; filters run early. Do not merge normal-body and funclet dataflow, and do not place values in registers across a funclet boundary in the semantic model. If the body design later needs host exceptions, that is a separate EH plan.
- **Cross-indirect:** An unknown target means unknown argument consumption, unknown return class, unknown clobbers and unknown memory effects. A typed function pointer/vtable table is the only sound way to attach a signature; otherwise the site is unresolved. A local jump table is different: its targets are within the function and needed for CFG recovery, not an ABI target-resolution problem.

### 3.7 Fit with the current codebase

- The current `src/abi/abi_inference.h` cleanly separates evidence (`AbiFacts`/`AbiEvidence`) from generic policy/checks and emits body-only inferred ABI with diagnostics. That is the right architecture and matches the literature's "prototype facts + inferred prototype" pattern. Keep it.
- The `AbiFacts` header explicitly lists facts not yet present or not analyzed (tail targets, byval copy shape, flags across calls, address-taken/function-pointer uses, return-consumption placeholders). Those omissions are precisely why an ABI inference pass should remain conservative and why call-site/return corroboration is a natural next increment [age-engine AbiFacts].
- The current analyzer has a forward must-definedness dataflow and entry live-in facts. Adding a true backward liveness and a stack-slot reaching-definition pass would make call-site and return-use evidence stronger; this is an incremental extension, not a decompiler rewrite.
- Do not replace the existing decoder/ABI inference with Ghidra/Hex-Rays/Binary Ninja. Use them to cross-check selected functions and to study edge cases; the production path should stay machine-fact-driven and fail-closed.

## 4. Minimal practical ABI-detection/dataflow path

The following path is deliberately small enough to build in C++ over the existing decoder and ABI facts. It borrows established algorithms but does not build a general decompiler. It should be evaluated on a frozen sample of AGE functions and compared with independent Ghidra/angr hypotheses.

### 4.1 Inputs and preprocessing

1. Root set: PE entry/exports, direct call/jmp targets (validated against PE), import/CRT/known callback candidates. Keep address-taken/vtable targets as candidates, not confirmed functions.
2. Function bodies: root-driven CFG recovery; stop at normal returns, tails, and known EH boundaries. Do not decode padding. Reject or explicitly model unresolved indirect jumps and calls.
3. EH separation: parse FS:[0]-style registration/prologue patterns and exception function/scope tables; classify handlers, funclets, chunks and shared chunks. Exclude them from normal ABI. Keep them available for later EH analysis.
4. Call graph: direct calls, imports, known callbacks. Indirect call targets remain unresolved by policy. Tail jumps are tracked separately from intra-function branches.

### 4.2 Stack/frame pass

Use a finite lattice per program point:

```
StackState = { esp_delta, ebp_delta, frame_model, validity }
validity ∈ { Exact, Top }   // Top = unknown; no guessed offsets
```

- Transfer for `push`/`pop`, `sub/add esp,imm`, `mov ebp,esp`, `mov esp,ebp`, `leave`, `ret`/`ret imm`, prologue/epilogue helpers, EH prologues, `alloca`/probe, fuzzy-SP.
- Meet at a join: equal exact values keep; mismatch becomes Top. Top for an operation that needs a frame base is a diagnostic, not a fallback.
- Classify memory accesses relative to the entry stack/frame: argument slot, local, saved register, outgoing argument slot, EH state, stack cookie, or unknown.
- Record normal returns separately from EH returns; record `ret imm` and caller cleanup.

This is a standard abstract interpretation over a tiny domain [44][45]. It is not full value analysis and should not try to compute arbitrary pointers.

### 4.3 Dataflow facts

At minimum, compute:

- **Entry live-in:** GPRs (and optionally XMM/ST0) read before write on some normal path at entry. Use backward liveness or a forward must-definedness analysis; record flags separately.
- **Stack argument reads:** reads of entry-relative stack slots before any local write, with width and slot identity. Reaching definitions or a definedness pass distinguishes caller-provided from locally written slots.
- **Normal returns:** EAX/EDX/ST0/XMM writes and `ret imm`; separate tail jumps.
- **Callee-saved save/restore:** EBX/ESI/EDI/EBP where the function has a save and matching restore; distinguish from incoming parameters.
- **Call-site facts:** at each call, the values/registers/stack slots set up, outgoing stack bytes, immediate cleanup and other caller-side stack adjustments attributable to the call (including deferred pops), and return-register consumption after the call. Treat calls as uses of argument locations and defs of caller-saved/return locations. Do not attribute stack cleanup by textual adjacency alone.
- **Unknown call effects:** conservative clobber/no-information; never infer a signature from a single use.

The textbook equations are:

```
live_in[b]  = use[b] ∪ (live_out[b] \ def[b])
live_out[b] = ⋃ live_in[s]                  for s ∈ successors(b)

rd_in[b]    = ⋃ rd_out[p]                   for p ∈ predecessors(b)
rd_out[b]   = gen[b] ∪ (rd_in[b] \ kill[b])
```

These are sufficient for an ABI prototype; no SSA is required. If a must-definedness analysis is preferred for entry/stack facts, use the same CFG and record "definitely defined" bits; an under-approximation must lead to "unknown", not "parameter".

### 4.4 ABI inference

1. **Seed from known contracts:** imports/exports, CRT manifest, Win32/COM prototypes, callback registration APIs, explicit user overrides. These may be stronger than body inference; they still need win32/CRT coverage and validation.
2. **Callee-side candidate:** derive possible parameter locations/classes from entry live-ins and stack argument reads; return class from exit writes and return use; cleanup from normal `ret imm`; sret/this/varargs from evidence.
3. **Caller-side candidate:** derive arguments actually provided; cleanup actually performed; return usage. Compare with callee-side candidate.
4. **Constraint propagation:** require a callee's ABI to be compatible with every direct caller's provision and return use; require stack-arg reads to lie inside the parameter area; require the declared stack argument span to be consistent with the normal `ret imm` cleanup (extra caller-prepared bytes are recorded separately); require saved registers not to be treated as incoming parameters unless evidence supports it. Multi-signature functions produce variants or fail; they do not get a silent union.
5. **Conservative bounds:** if exact counts are not yet provable, separately record minimum consumed and maximum prepared (the idea behind TypeArmor/angr's two-sided analysis [48][22]). Do not collapse them into one guessed exact signature.
6. **Output:** `AbiFacts` facts plus per-function `GuestAbi` and per-call-site facts; diagnostics for unknown frame, conflicting conventions, unresolved stack args, missing return evidence, sret/varargs uncertainty, indirect-call signature missing.
7. **Validate:** direct callers/callees are compatible after explicitly recording unused/extra stack bytes; import/CRT prototypes agree; no normal function is treated as EH funclet; all unresolved items are listed. A second independent oracle (Ghidra/angr) is useful for sample-based disagreement analysis, not as runtime input.

### 4.5 What to borrow at each step

- **CFG/function boundaries:** Ghidra's entry-driven control-flow model [3]; existing age-engine discovery.
- **Stack/frame and calling convention:** Ghidra prototype model and auto-parameters [1][2]; Microsoft x86 ABI [33][34][35][36].
- **Liveness/reaching definitions:** standard dataflow; TypeArmor's callee use-def + callsite liveness [48]; angr's caller+callee synthesis [22].
- **Call facts (unused args, extra pop, sret-like return, incidental return):** angr FactCollector schema [22].
- **Constraint engine:** the current generic `abi_inference` checks; no new decompiler.
- **Later body value flow:** Van Emmerik/SSA thesis [18], Cytron/Braun [40][41]; keep it analysis-only.
- **x87/FP:** Berkeley SoftFloat value operations [38][39]; use explicit rounding modes, no guest FENV.

### 4.6 Acceptance criteria for the ABI prototype

- Every direct call site is either compatible with a callee ABI (with unused/extra stack bytes recorded separately) or produces a specific unresolved diagnostic.
- Every normal function has a frame model (or an explicit `frame_unknown`) and a normal-return set separate from EH.
- Every entry live-in GPR is explained as a parameter, `this`, a saved/restored value or an explicit unknown; unexplained reads are reported.
- Stack argument reads and `ret imm`/caller cleanup are accounted for separately; conflicts are errors, not silently coerced.
- Functions with multiple observed call shapes are represented as variants or unresolved, not forced to one signature.
- Indirect calls/vtable slots with no typed signature are reported as unresolved, not converted to generic FFI.
- Known corpus counterexamples (ST0/EDX:EAX returns, false register args, unused extra args, by-value aggregate parameters, fastcall cleanup mismatch, multi-signature functions) behave as explicit facts or diagnostics [local ABI report].

## 5. Verification notes and limitations

### Verified against primary/official material

- Ghidra decompiler concepts, SSA/varnode/HighVariable/prototype model, auto-parameters, unaffected/killed-by-call, varargs and call-fixups [1][2][3]; Ghidra license [6].
- Binary Ninja BNIL levels, SSA forms, MLIL variable/type/call/dataflow role [8]; commercial licensing [9][10].
- IDA explicit call-type mechanism and custom storage [11]; headless/OEM availability [13].
- RetDec supported architectures/features, component-library reuse and limited maintenance [14]; MIT license [15].
- Boomerang x86-32/C output and BSD-style license [16][17]; Van Emmerik thesis abstract/SSA claims [18].
- Snowman/SmartDec support and GPLv3 metadata [19][20].
- angr calling-convention analysis and variable-recovery documentation [22][23]; BSD-2-Clause license [24].
- Miasm framework capabilities, block-level SSA and GPLv2 [25][26][27].
- LLVM SSA/constraints/exception handling and license [28][29][30].
- Zydis/Capstone decoder scope and licenses [31][32].
- Microsoft x86 argument passing, thiscall, fastcall, cdecl and `/fp` [33][34][35][36][37].
- SoftFloat release 3e features and license [38][39].

### Relied on abstracts, snippets or secondary descriptions (not full-text experiments)

- TypeArmor's callsite/callee signature analysis: read from the IEEE abstract and paper metadata; not run or reimplemented [48].
- Lin & Gao's compiler-optimization/signature-recovery study: title, DOI, abstract and indexed snippets; not full paper [49].
- CDA's multi-decompiler signature recovery: abstract [50].
- Retypd type inference: arXiv abstract and paper metadata [46].
- Caballero & Lin type-inference survey: abstract [47].
- Skochinsky's MSVC x86 EH/RTTI talk: known public reference; the linked PDF was not fetched successfully in this session [52].
- SoftFloat's per-operation APIs and global mode variables are described by its README/docs; the wrapping details are a recommendation, not tested [38].

### What was not done

- No decompiler was run on AGE. No Ghidra/IDA/Binary Ninja/angr output was benchmarked for accuracy on this corpus.
- No product code, tests, truth docs, data, requirements, corpus or `AGENTS.md` were modified.
- No build, CTest, pnpm test, or runtime experiment was run. Corpus counts and examples are taken from the repository's existing ABI verification/audit and are not independently re-measured in this note.
- License statements were checked on 2026-12-21 against official repositories/pages; re-check before adding a dependency.

## 6. References

1. Ghidra. *Decompiler Concepts* (P-code, varnodes, SSA, HighVariable, prototype models, auto-parameters). https://ghidradocs.com/12.2_PUBLIC/help/Decompiler/help/topics/DecompilePlugin/DecompilerConcepts.html
2. Ghidra. *Program Annotations Affecting the Decompiler* (variable arguments, call-fixups, prototypes, stack annotations). https://ghidradocs.com/12.2_PUBLIC/help/Decompiler/help/topics/DecompilePlugin/DecompilerAnnotations.html
3. Ghidra. *Decompiler Introduction* (control-flow tracing from entry; calls fall through). https://github.com/NationalSecurityAgency/ghidra/blob/c4273522/Ghidra/Features/Decompiler/src/main/help/help/topics/DecompilePlugin/DecompilerIntro.html
4. Ghidra Doxygen. `ghidra::Heritage` (SSA phi placement and renaming). https://ghidradocs.com/11.1.1_PUBLIC/docs/DecompilerDoxygen/html/classghidra_1_1Heritage.html
5. Ghidra Doxygen. `ghidra::JumpTable` (switch-table recovery). https://ghidradocs.com/12.1_PUBLIC/docs/DecompilerDoxygen/html/classghidra_1_1JumpTable.html
6. Ghidra repository metadata, Apache-2.0. https://api.github.com/repos/NationalSecurityAgency/ghidra
7. Ghidra API. *DecompInterface*. https://ghidra.re/ghidra_docs/api/ghidra/app/decompiler/DecompInterface.html
8. Binary Ninja. *BNIL Overview* (LLIL/MLIL/HLIL and SSA forms). https://docs.binary.ninja/dev/bnil-overview.html
9. Binary Ninja. *FAQ* (licensing/commercial use). https://binary.ninja/faq/
10. Binary Ninja. *Purchase / editions*. https://binary.ninja/purchase/
11. Hex-Rays. *Set call type* (indirect-call argument recovery and user-defined call types). https://docs.hex-rays.com/9.1/user-guide/decompiler/interactive/cmd_set_call_type
12. Hex-Rays. *Decompiler availability by edition*. https://docs.hex-rays.com/editions-and-licenses/ida-features-by-edition/decompiler-availability-by-edition
13. Hex-Rays. *Use idalib to power your tools and products* (headless/OEM licensing). https://hex-rays.com/blog/idalib-powers-products-with-oem-license
14. Avast. *RetDec README* (features, component libraries, limited maintenance). https://github.com/avast/retdec
15. RetDec repository metadata, MIT. https://api.github.com/repos/avast/retdec
16. Boomerang. *README* (x86-32, C output, BSD-licensed). https://github.com/BoomerangDecompiler/boomerang
17. Boomerang. *LICENSE.TERMS*. https://github.com/BoomerangDecompiler/boomerang/blob/develop/LICENSE.TERMS
18. M. Van Emmerik, *Static Single Assignment for Decompilation*, PhD thesis, University of Queensland, 2007. https://yurichev.com/mirrors/vanEmmerik_ssa.pdf
19. Snowman. *README* (x86/AMD64/ARM decompiler; GUI/CLI/IDA/library). https://github.com/yegord/snowman
20. SmartDec repository metadata, GPL-3.0. https://api.github.com/repos/smartdec/smartdec
21. angr. *README* (lifting, CFG, data-dependency, VSA, decompilation). https://github.com/angr/angr
22. angr API. *CallingConventionAnalysis* and *FactCollector*. https://docs.angr.io/en/v10.0.2/api/angr.analyses.calling_convention.html
23. angr API. *VariableRecovery* / *VariableRecoveryFast*. https://docs.angr.io/en/v10.0.2/api/angr.analyses.variable_recovery.html
24. angr repository metadata, BSD-2-Clause. https://api.github.com/repos/angr/angr
25. Miasm. *README* (GPLv2 framework; IR, emulation, symbolic execution). https://miasm.re/miasm_doxygen/md__home_serpilliere_projet_test_doc_miasm_miasm__r_e_a_d_m_e.html
26. Miasm API. *SSA* and *SSABlock*. https://miasm.re/miasm_doxygen/classmiasm_1_1analysis_1_1ssa_1_1_s_s_a.html
27. Miasm repository metadata, GPL-2.0. https://api.github.com/repos/cea-sec/miasm
28. LLVM. *Language Reference Manual* (SSA, calling conventions, constrained FP). https://llvm.org/docs/LangRef.html
29. LLVM. *Exception Handling in LLVM* (Itanium vs Windows EH, funclets, SEH filters). https://llvm.org/docs/ExceptionHandling.html
30. LLVM. *Developer Policy / license* (Apache-2.0 with LLVM exceptions). https://llvm.org/docs/DeveloperPolicy.html
31. Zydis repository (x86/x64 decoder, MIT). https://github.com/zyantific/zydis
32. Capstone. *Prominent features* (BSD-licensed disassembly framework). https://www.capstone-engine.org/features.html
33. Microsoft. *Argument Passing and Naming Conventions* (x86 return values, cleanup, conventions). https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions?view=msvc-170
34. Microsoft. *`__thiscall`*. https://learn.microsoft.com/en-us/cpp/cpp/thiscall?view=msvc-170
35. Microsoft. *`__fastcall`*. https://learn.microsoft.com/en-us/cpp/cpp/fastcall?view=msvc-170
36. Microsoft. *`__cdecl`*. https://learn.microsoft.com/en-us/cpp/cpp/cdecl?view=msvc-170
37. Microsoft. *`/fp` (Specify floating-point behavior)*. https://learn.microsoft.com/en-us/cpp/build/reference/fp-specify-floating-point-behavior?view=msvc-170
38. J. Hauser. *Berkeley SoftFloat* (80-bit, rounding modes, exception flags). https://www.jhauser.us/arithmetic/SoftFloat.html
39. Berkeley SoftFloat. *License*. https://github.com/ucb-bar/berkeley-softfloat-3/blob/master/COPYING.txt
40. R. Cytron, J. Ferrante, B. K. Rosen, M. N. Wegman, F. K. Zadeck. *Efficiently Computing Static Single Assignment Form and the Control Dependence Graph*. ACM TOPLAS, 1991. https://doi.org/10.1145/115372.115320
41. M. Braun, S. Buchwald, S. Hack, R. Leißa, C. Mallon, A. Zwinkau. *Simple and Efficient Construction of Static Single Assignment Form*. CC 2013. https://doi.org/10.1007/978-3-642-37051-9_6
42. K. D. Cooper, T. J. Harvey, K. Kennedy. *A Simple, Fast Dominance Algorithm*. 2001. https://hipersoft.rice.edu/grads/publications/dom14.pdf
43. M. N. Wegman, F. K. Zadeck. *Constant Propagation with Conditional Branches*. ACM TOPLAS, 1991. https://doi.org/10.1145/103135.103136
44. G. A. Kildall. *A Unified Approach to Global Program Optimization*. POPL 1973. https://doi.org/10.1145/512927.512945
45. P. Cousot, R. Cousot. *Abstract Interpretation: A Unified Lattice Model for Static Analysis of Programs by Construction or Approximation of Fixpoints*. POPL 1977. https://doi.org/10.1145/512950.512973
46. M. Noonan, A. Loginov, D. Cok. *Polymorphic Type Inference for Machine Code* (Retypd). PLDI 2016. https://arxiv.org/abs/1603.05495
47. J. Caballero, Z. Lin. *Type Inference on Executables*. ACM Computing Surveys, 2016. https://doi.org/10.1145/2896499
48. V. van der Veen et al. *A Tough Call: Mitigating Advanced Code-Reuse Attacks at the Binary Level* (TypeArmor). IEEE S&P 2016. https://doi.org/10.1109/SP.2016.60
49. Y. Lin, D. Gao. *When Function Signature Recovery Meets Compiler Optimization*. IEEE S&P 2021. https://doi.org/10.1109/SP40001.2021.00006
50. H. Huang et al. *Recover Function Signature from Combined Constraints* (CDA). ACM CCS 2025. https://doi.org/10.1145/3719027.3765089
51. Z. L. Chua, S. Shen, P. Saxena, Z. Liang. *Neural Nets Can Learn Function Type Signatures from Binaries* (EKLAVYA). USENIX Security 2017. https://www.usenix.org/conference/usenixsecurity17/technical-sessions/presentation/chua
52. I. Skochinsky. *Compiler Internals: Exceptions and RTTI* (Recon 2012). https://hexblog.com/wp-content/uploads/2012/06/Recon-2012-Skochinsky-Compiler-Internals.pdf
