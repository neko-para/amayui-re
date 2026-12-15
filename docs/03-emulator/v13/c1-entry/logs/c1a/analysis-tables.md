# C1a analysis tables

## Entry-origin histogram (all 8,331 components / 34,161 entries)

| origin flag | entries | distinct EAs |
|---|---:|---:|
| component-root | 8331 | 8331 |
| call-return | 25401 | 25401 |
| static-jcc-fallthrough | 2452 | 2452 |
| static-jmp | 958 | 958 |
| jump-table-d21 | 6 | 6 |
| folded-jump-table-item | 1287 | 1287 |

`c1a-audit: origin-basis components=8331 entries(component-entries-sum)=34161 unique-eas=34161 dispatch-entries=34161 non-root=25830`

`c1a-audit: origin-overlap-hist (flag-count -> entries): 1=30340 2=3379 3=431 4=11`

`c1a-audit: origin-primary (precedence root>call-return>jcc>jmp>d21>folded): component-root=8331 call-return=25254 static-jcc-fallthrough=101 static-jmp=1 jump-table-d21=0 folded-jump-table-item=474 other=0`

### Root origin (live component roots)

| root origin | components |
|---|---:|
| closure-root | 1332 |
| promoted | 473 |
| soft-call | 2579 |
| soft-data | 2832 |
| soft-jmptab | 663 |
| soft-store | 452 |

## External target inventory (all-component audit)


### Static control-flow edges (target.<edge>.<src>.<class>)

| key | sites | distinct EAs |
|---|---:|---:|
| target.call-return.D.DNonRootEntry | 1 | 1 |
| target.call-return.D.DRoot | 135 | 135 |
| target.call-return.D.Dropped | 6 | 6 |
| target.call-return.D.Local | 25101 | 25101 |
| target.call-return.U.Local | 164 | 164 |
| target.call.D.DRoot | 19966 | 3544 |
| target.call.D.Local | 13 | 11 |
| target.call.D.UExceptionEntry | 1 | 1 |
| target.call.U.DRoot | 112 | 54 |
| target.call.U.UExceptionEntry | 1 | 1 |
| target.fallthrough.D.DNonRootEntry | 7 | 7 |
| target.fallthrough.D.DRoot | 286 | 286 |
| target.fallthrough.D.Local | 9793 | 9793 |
| target.fallthrough.U.Local | 27 | 27 |
| target.jcc-fall.D.DNonRootEntry | 1 | 1 |
| target.jcc-fall.D.DRoot | 71 | 71 |
| target.jcc-fall.D.Local | 23574 | 23574 |
| target.jcc-fall.U.Local | 77 | 77 |
| target.jcc.D.DNonRootEntry | 122 | 40 |
| target.jcc.D.DRoot | 580 | 174 |
| target.jcc.D.Local | 22946 | 19146 |
| target.jcc.D.UExceptionEntry | 2 | 2 |
| target.jcc.U.Local | 77 | 58 |
| target.jmp.D.DNonRootEntry | 146 | 21 |
| target.jmp.D.DRoot | 2609 | 623 |
| target.jmp.D.Local | 4896 | 3970 |
| target.jmp.D.UExceptionEntry | 2 | 2 |
| target.jmp.U.DRoot | 2 | 2 |
| target.jmp.U.Local | 14 | 10 |

### Call operands not statically resolved / IAT-shaped

| key | sites | distinct EAs |
|---|---:|---:|
| dyncall.D.dynamic-call | 3018 | 0 |
| dyncall.D.import-reg-nonshell | 367 | 0 |
| dyncall.D.import-reg-shell | 111 | 0 |
| dyncall.D.import-slot-nonshell | 1413 | 0 |
| dyncall.D.import-slot-shell | 354 | 0 |
| dyncall.U.dynamic-call | 27 | 0 |
| dyncall.U.import-reg-nonshell | 2 | 0 |
| dyncall.U.import-reg-shell | 6 | 0 |
| dyncall.U.import-slot-nonshell | 11 | 0 |
| dyncall.U.import-slot-shell | 5 | 0 |

### Indirect jmp sites

| key | sites | distinct EAs |
|---|---:|---:|
| dynjmp.D.dynamic-jmp | 166 | 0 |
| dynjmp.D.import-thunk | 328 | 0 |

### Jump-table / devirt inventory

| key | sites | distinct EAs |
|---|---:|---:|
| jmptab.item.DNonRootEntry | 17 | 16 |
| jmptab.item.DRoot | 58 | 58 |
| jmptab.item.Local | 639 | 578 |
| jmptab.switch.emitted | 65 | 0 |
| jmptab.switch.not-emitted | 5 | 0 |
| jmptab.table.all-local | 46 | 0 |
| jmptab.table.mixed | 19 | 0 |
| jmptab.table.no-local | 5 | 0 |

### Known host / exception entries

| key | sites | distinct EAs |
|---|---:|---:|
| known.U-hook-root-4BA6B0.root.UExceptionRoot | 1 | 1 |
| known.U-hook-root-4BA890.root.UExceptionRoot | 1 | 1 |
| known.U-seh-root-41389A.root.UExceptionRoot | 1 | 1 |
| known.U-seh-root-513B90.root.UExceptionRoot | 1 | 1 |
| known.host-hook-recovery.entry.UExceptionEntry | 1 | 1 |
| known.host-hook-skip-logo.entry.UExceptionEntry | 1 | 1 |
| known.known-seh-continuation-4BB51C.entry.UExceptionEntry | 1 | 1 |
| known.plugin-opcode-init.entry.UExceptionEntry | 1 | 1 |

### Static calls into import thunks

| key | sites | distinct EAs |
|---|---:|---:|
| calltarget.import-thunk.D | 452 | 313 |
| calltarget.import-thunk.U | 14 | 14 |

## Tail candidates (protoTailKindOf rules; sites vs distinct)

| selection | selected roots | droot sites | droot distinct | uref sites | uref distinct | uref classes |
|---|---:|---:|---:|---:|---:|---|
| survivors | 6839 | 2634 | 556 | 428 | 158 | NonRootEntry sites=157 distinct=40; Root sites=270 distinct=117; UExceptionEntry sites=1 distinct=1 |
| target-D-survivors | 6837 | 2632 | 555 | 429 | 159 | NonRootEntry sites=157 distinct=40; Root sites=270 distinct=117; UExceptionEntry sites=2 distinct=2 |
| requested | 8331 | 3549 | 818 | 279 | 61 | NonRootEntry sites=276 distinct=59; UExceptionEntry sites=3 distinct=2 |
| target-D-requested | 8327 | 3546 | 817 | 280 | 62 | NonRootEntry sites=276 distinct=59; UExceptionEntry sites=4 distinct=3 |

Control (1,332 requested / 1,003 survivors):

`c1a-audit: tail survivors selected=1003 droot-sites=16 droot-distinct=13 uref-sites=225 uref-distinct=63`

`c1a-audit: tail survivors uref-class=NonRootEntry sites=110 distinct=13`

`c1a-audit: tail survivors uref-class=Root sites=115 distinct=50`

`c1a-audit: tail target-D-survivors selected=1003 droot-sites=16 droot-distinct=13 uref-sites=225 uref-distinct=63`

`c1a-audit: tail target-D-survivors uref-class=NonRootEntry sites=110 distinct=13`

`c1a-audit: tail target-D-survivors uref-class=Root sites=115 distinct=50`

`c1a-audit: tail requested selected=1332 droot-sites=40 droot-distinct=31 uref-sites=311 uref-distinct=91`

`c1a-audit: tail requested uref-class=NonRootEntry sites=118 distinct=16`

`c1a-audit: tail requested uref-class=Root sites=193 distinct=75`

`c1a-audit: tail target-D-requested selected=1330 droot-sites=40 droot-distinct=31 uref-sites=310 uref-distinct=90`

`c1a-audit: tail target-D-requested uref-class=NonRootEntry sites=118 distinct=16`

`c1a-audit: tail target-D-requested uref-class=Root sites=192 distinct=74`

## N initial (76 distinct non-root D entries)

| EA | owner | reasons |
|---|---|---|
| 0x0040C9BA | 0x0040C9A5 | static-tail |
| 0x0040CA94 | 0x0040CA7F | static-tail |
| 0x00410DBD | 0x00410C00 | static-tail |
| 0x0041152C | 0x0041151B | static-tail |
| 0x0041B69C | 0x0041B688 | static-tail |
| 0x0042A4F9 | 0x0042A4ED | static-tail |
| 0x0042A949 | 0x0042A82C | static-tail |
| 0x0042BD96 | 0x0042BD7A | static-tail |
| 0x0042BD9E | 0x0042BA00 | static-tail |
| 0x0042BDC7 | 0x0042BA00 | static-tail |
| 0x004346EC | 0x004344A0 | call-return |
| 0x0043ED3C | 0x0043ECFB | static-tail |
| 0x0043FEF7 | 0x0043FEB6 | static-tail |
| 0x00440035 | 0x0044001C | static-tail |
| 0x0044046A | 0x00440429 | static-tail |
| 0x00440488 | 0x00440429 | static-tail |
| 0x004419FB | 0x004419C1 | static-tail |
| 0x00441B87 | 0x00441410 | static-tail |
| 0x004420B1 | 0x00442078 | static-tail |
| 0x0044242E | 0x00441E10 | static-tail |
| 0x00443348 | 0x00443301 | static-tail |
| 0x00443A9F | 0x00441E10 | static-tail |
| 0x004444AD | 0x004444A2 | static-tail |
| 0x00445109 | 0x004450FA | static-tail |
| 0x00448FDE | 0x00448050 | jump-table |
| 0x0044914F | 0x00448050 | jump-table |
| 0x004492B4 | 0x00448050 | jump-table |
| 0x0044942F | 0x00448050 | jump-table |
| 0x00449594 | 0x00448050 | jump-table |
| 0x0044959B | 0x00448050 | jump-table |
| 0x0044964D | 0x00448050 | jump-table |
| 0x00449691 | 0x00448050 | jump-table |
| 0x004496D7 | 0x00448050 | jump-table |
| 0x00449718 | 0x00448050 | jump-table |
| 0x00449839 | 0x00448050 | jump-table |
| 0x00449A37 | 0x00448050 | jump-table |
| 0x00449C3D | 0x00448050 | jump-table |
| 0x00449E39 | 0x00448050 | jump-table |
| 0x0044A041 | 0x00448050 | jump-table |
| 0x0044A175 | 0x00448050 | jump-table |
| 0x00454536 | 0x0045452C | static-tail |
| 0x0046EC69 | 0x0046EC4B | static-tail |
| 0x00473E44 | 0x00473630 | static-tail |
| 0x00474295 | 0x00474277 | static-tail |
| 0x0047AB88 | 0x0047AB73 | static-tail |
| 0x00481C26 | 0x00481BD0 | static-tail |
| 0x0048485C | 0x0048485A | static-tail |
| 0x00495479 | 0x00495250 | static-tail |
| 0x0049F12F | 0x0049F020 | static-tail |
| 0x0049F6EA | 0x0049F6E5 | static-tail |
| 0x004AA534 | 0x004AA51F | static-tail |
| 0x004AA61A | 0x004AA605 | static-tail |
| 0x004B3F59 | 0x004B3F50 | static-tail |
| 0x004B3F60 | 0x004B3F50 | static-tail |
| 0x004B3F6B | 0x004B3F50 | static-tail |
| 0x004BA0C7 | 0x004BA0BE | static-tail |
| 0x004C7723 | 0x004C7220 | static-tail |
| 0x004C7D8E | 0x004C78F4 | static-tail |
| 0x004C7E1B | 0x004C78F4 | static-tail |
| 0x004CA549 | 0x004CA280 | static-tail |
| 0x004E75DC | 0x004E7530 | static-tail |
| 0x004E77B3 | 0x004E7698 | static-tail |
| 0x004E7A34 | 0x004E7960 | static-tail |
| 0x004EB7E8 | 0x004EB7E3 | static-tail |
| 0x004EDBCE | 0x004EDBB4 | static-tail |
| 0x004EE4BE | 0x004EE4B5 | static-tail |
| 0x004EF54B | 0x004EF517 | static-tail |
| 0x004EF7FA | 0x004EF7F4 | static-tail |
| 0x004EFA27 | 0x004EF994 | static-tail |
| 0x004F02BA | 0x004F02B2 | static-tail |
| 0x004F9019 | 0x004F8434 | static-tail |
| 0x00509B01 | 0x00509AFC | static-tail |
| 0x0050C319 | 0x0050C314 | static-tail |
| 0x0050C764 | 0x0050C75F | static-tail |
| 0x0050CA11 | 0x0050CA0C | static-tail |
| 0x005124C6 | 0x005124C1 | static-tail |

N rows in log: 76

`c1a-audit: N-initial distinct-main-needs=76 distinct-extra-needs=0`

`c1a-audit: N-reason static-tail distinct-eas=59 reason-hits=276`

`c1a-audit: N-reason static-call distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason call-return distinct-eas=1 reason-hits=1`

`c1a-audit: N-reason jump-table distinct-eas=16 reason-hits=17`

`c1a-audit: N-reason known-external distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason nonentry-block distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason jmptab-nonentry distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason unknown-target distinct-eas=0 reason-hits=0`

`c1a-audit: promotion-sim baseline components=8331 (initial=8331) D-roots=8327 U-entries=168 N=76 folded-components=578`

`c1a-audit: promotion round=1 promoted-cumulative=76 components=8407 D-roots=8403 U-entries=168 N-after-round=2 folded-components=549`

`c1a-audit: promotion round=1 new-N-ea 0x004E75E4 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=1 new-N-ea 0x004E7A47 owner=0x004E7960 reasons=static-tail`

`c1a-audit: promotion round=2 promoted-cumulative=78 components=8409 D-roots=8405 U-entries=168 N-after-round=1 folded-components=547`

`c1a-audit: promotion round=2 new-N-ea 0x004E75EC owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=3 promoted-cumulative=79 components=8410 D-roots=8406 U-entries=168 N-after-round=1 folded-components=546`

`c1a-audit: promotion round=3 new-N-ea 0x004E75F4 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=4 promoted-cumulative=80 components=8411 D-roots=8407 U-entries=168 N-after-round=1 folded-components=545`

`c1a-audit: promotion round=4 new-N-ea 0x004E75FC owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=5 promoted-cumulative=81 components=8412 D-roots=8408 U-entries=168 N-after-round=1 folded-components=544`

`c1a-audit: promotion round=5 new-N-ea 0x004E7604 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=6 promoted-cumulative=82 components=8413 D-roots=8409 U-entries=168 N-after-round=1 folded-components=543`

`c1a-audit: promotion round=6 new-N-ea 0x004E7617 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=7 promoted-cumulative=83 components=8414 D-roots=8410 U-entries=168 N-after-round=0 folded-components=542`

`c1a-audit: promotion-sim result fixed-point=yes promoted-total=83 sim-rounds=7 components=8414 D-roots=8410 U-entries=168 expected-table-rows=8578 remaining-N=0`

## Known callback EAs (51 = 2 already-D + 49 remaining)

| EA | producer/role | component root | root origin | entries | closure-root | T0 probe result | skip reason | U exception |
|---|---|---|---|---:|---|---|---|---|
| 0x0045EAC0 | font EnumFontFamiliesExA | yes | closure-root | 6 | yes | eligible | - | no |
| 0x004B92F0 | WndProc / DispatchMessageA | yes | closure-root | 146 | yes | eligible | - | no |
| 0x0043BEA0 | DDraw EnumDisplayModes | yes | soft-jmptab | 1 | no | eligible | - | no |
| 0x004D5E40 | winmm timeSetEvent fptc | yes | soft-jmptab | 2 | no | eligible | - | no |
| 0x004F80E0 | locale EnumSystemLocalesA | yes | soft-jmptab | 8 | no | skip | proto-dabi v13 S5: call site 0x4F8124 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004F8124 | no |
| 0x0047A1B0 | mesh CreateFrame | yes | soft-data | 3 | no | eligible | - | no |
| 0x0047A620 | mesh CreateMeshContainer | yes | soft-data | 3 | no | eligible | - | no |
| 0x00479290 | mesh DestroyFrame | yes | soft-data | 3 | no | eligible | - | no |
| 0x0047A220 | mesh DestroyContainer | yes | soft-data | 3 | no | eligible | - | no |
| 0x004D23F0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D2410 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x00487BC0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004CFCF0 | dshow renderer | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5780 | dshow renderer | yes | soft-data | 12 | no | skip | proto-dabi v13 S5: call site 0x4D57AF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D57AF | no |
| 0x004D5860 | dshow renderer | yes | soft-data | 13 | no | skip | proto-dabi v13 S5: call site 0x4D5890 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D5890 | no |
| 0x004D5980 | dshow renderer | yes | soft-data | 13 | no | skip | proto-dabi v13 S5: call site 0x4D59B0 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D59B0 | no |
| 0x004D3BB0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004CFD60 | dshow renderer | yes | soft-data | 5 | no | skip | proto-dabi v13 S5: call site 0x4CFD8F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFD8F | no |
| 0x004D30A0 | dshow renderer | yes | soft-data | 3 | no | eligible | - | no |
| 0x004D02B0 | dshow renderer | yes | soft-data | 9 | no | skip | proto-dabi v13 S5: call site 0x4D02DF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D02DF | no |
| 0x004CFE70 | dshow source | yes | soft-data | 6 | no | skip | proto-dabi v13 S5: call site 0x4CFEA2 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFEA2 | no |
| 0x004CFF20 | dshow source | yes | soft-data | 7 | no | skip | proto-dabi v13 S5: call site 0x4CFF52 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFF52 | no |
| 0x004CFFF0 | dshow source | yes | soft-data | 2 | no | skip | proto-dabi v13 S5: call site 0x4D0022 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0022 | no |
| 0x004CFD30 | dshow source | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D2C70 | dshow IPin | yes | soft-data | 8 | no | skip | proto-dabi v13 S5: call site 0x4D2CBF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D2CBF | no |
| 0x004D0D00 | dshow IPin | yes | soft-data | 15 | no | skip | proto-dabi v13 S5: call site 0x4D0D55 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0D55 | no |
| 0x004D1060 | dshow IPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D55E0 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5610 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5600 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D1250 | dshow IMemInputPin | yes | soft-data | 6 | no | skip | proto-dabi v13 S5: call site 0x4D129E matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D129E | no |
| 0x004D1310 | dshow IMemInputPin | yes | soft-data | 5 | no | skip | proto-dabi v13 S5: call site 0x4D135F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D135F | no |
| 0x004D4730 | dshow IMemInputPin | yes | soft-data | 8 | no | skip | proto-dabi v13 S5: call site 0x4D4781 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D4781 | no |
| 0x00402970 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00402990 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D6E20 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00402C70 | dshow IAsyncReader | yes | soft-data | 13 | no | eligible | - | no |
| 0x00402DA0 | dshow IAsyncReader | yes | soft-data | 10 | no | eligible | - | no |
| 0x00403030 | dshow IAsyncReader | yes | soft-data | 3 | no | eligible | - | no |
| 0x00402EE0 | dshow IAsyncReader | yes | soft-data | 11 | no | eligible | - | no |
| 0x00403090 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004030C0 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004030E0 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00403100 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D0460 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |
| 0x004D04C0 | dshow CEnumPins | yes | soft-data | 2 | no | skip | proto-dabi v13 S5: call site 0x4D04CA matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04CA | no |
| 0x004D04E0 | dshow CEnumPins | yes | soft-data | 3 | no | skip | proto-dabi v13 S5: call site 0x4D04EC matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04EC | no |
| 0x004D2920 | dshow CEnumPins | yes | soft-data | 7 | no | eligible | - | no |
| 0x004D0510 | dshow CEnumPins | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D0560 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |
| 0x004D2870 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |

`{"total":51,"roots":51,"nonRoots":0,"eligible":35,"skip":16,"u":0}`

## C1 dependency summary (audit-all)

| dependency key | sites | distinct |
|---|---:|---:|
| edge call src=D target=DRoot | 19966 | 3544 |
| edge call src=D target=UExceptionEntry | 1 | 1 |
| edge call src=D target=Local | 13 | 11 |
| edge call src=U target=DRoot | 112 | 54 |
| edge call src=U target=UExceptionEntry | 1 | 1 |
| edge call-return src=D target=DRoot | 135 | 135 |
| edge call-return src=D target=DNonRootEntry | 1 | 1 |
| edge call-return src=D target=Local | 25101 | 25101 |
| edge call-return src=D target=Dropped | 6 | 6 |
| edge call-return src=U target=Local | 164 | 164 |
| edge jmp src=D target=DRoot | 2609 | 623 |
| edge jmp src=D target=UExceptionEntry | 2 | 2 |
| edge jmp src=D target=DNonRootEntry | 146 | 21 |
| edge jmp src=D target=Local | 4896 | 3970 |
| edge jmp src=U target=DRoot | 2 | 2 |
| edge jmp src=U target=Local | 14 | 10 |
| edge jcc src=D target=DRoot | 580 | 174 |
| edge jcc src=D target=UExceptionEntry | 2 | 2 |
| edge jcc src=D target=DNonRootEntry | 122 | 40 |
| edge jcc src=D target=Local | 22946 | 19146 |
| edge jcc src=U target=Local | 77 | 58 |
| edge jcc-fall src=D target=DRoot | 71 | 71 |
| edge jcc-fall src=D target=DNonRootEntry | 1 | 1 |
| edge jcc-fall src=D target=Local | 23574 | 23574 |
| edge jcc-fall src=U target=Local | 77 | 77 |
| edge fallthrough src=D target=DRoot | 286 | 286 |
| edge fallthrough src=D target=DNonRootEntry | 7 | 7 |
| edge fallthrough src=D target=Local | 9793 | 9793 |
| edge fallthrough src=U target=Local | 27 | 27 |
| calltarget import-thunk.D | 452 | 313 |
| calltarget import-thunk.U | 14 | 14 |
| dyncall D.dynamic-call | 3018 | - |
| dyncall D.import-reg-nonshell | 367 | - |
| dyncall D.import-reg-shell | 111 | - |
| dyncall D.import-slot-nonshell | 1413 | - |
| dyncall D.import-slot-shell | 354 | - |
| dyncall U.dynamic-call | 27 | - |
| dyncall U.import-reg-nonshell | 2 | - |
| dyncall U.import-reg-shell | 6 | - |
| dyncall U.import-slot-nonshell | 11 | - |
| dyncall U.import-slot-shell | 5 | - |
| dynjmp D.dynamic-jmp | 166 | - |
| dynjmp D.import-thunk | 328 | - |
| jmptab jmptab.item.DNonRootEntry | 17 | 16 |
| jmptab jmptab.item.DRoot | 58 | 58 |
| jmptab jmptab.item.Local | 639 | 578 |
| jmptab jmptab.switch.emitted | 65 | 0 |
| jmptab jmptab.switch.not-emitted | 5 | 0 |
| jmptab jmptab.table.all-local | 46 | 0 |
| jmptab jmptab.table.mixed | 19 | 0 |
| jmptab jmptab.table.no-local | 5 | 0 |

`c1a-audit: dep-import-thunks roots=328 slot-in-shell=98 slot-not-in-shell=230 shim-shell-slots=48`

`c1a-audit: dep-jmptab-summary tables=70 all-local=46 mixed=19 no-local=5 switch-emitted=65 switch-not-emitted=5 items=714 nonlocal-items=75 distinct-nonlocal=74 D21-added=6 folded-components=578`

## Raw audit summary lines


`c1a-audit: role-def: soft-root-component-internal/promoted/closure = entry is a non-root entry inside a component whose root came from that origin; u-exception-component-entry = any entry of the 4 U components; host-hook/plugin-init/known-seh = EA in the generator's explicit policy set`

`c1a-audit: entry-origin-limits: runtime call/jmp targets (value on reg/stack/table), runtime SEH handler/transfer EAs from the exception chain, runtime shim stub EAs, and callbacks not in the known static set cannot be determined from generator data alone; the callback list is reported separately in the C1a report (not guessed from labels).`

`c1a-audit: selection requested=8331 (all-component-roots) probe-survivors=6839 target-D-requested=8327 target-D-survivors=6837 components=8331`

`c1a-audit: components total=8331 D-components=8327 U-components=4 entries=34161 non-root=25830 D-non-root=25666 U-entries=168`

`c1a-audit: check entries-union=34161 dispatch-entries=34161 OK; N-subset-of-entries=OK`

`c1a-audit: done`
