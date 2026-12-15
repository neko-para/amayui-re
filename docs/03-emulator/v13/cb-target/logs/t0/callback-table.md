
## Known callback EAs (51 = 2 already-D + 49 remaining)

| EA | producer/role | component root? | entries | closure-root | result | skip reason |
|---|---|---|---:|---|---|---|
| 0x0045EAC0 | font EnumFontFamiliesExA | yes | 6 | yes | eligible | - |
| 0x004B92F0 | WndProc / DispatchMessageA | yes | 146 | yes | eligible | - |
| 0x0043BEA0 | DDraw EnumDisplayModes | yes | 1 | no | eligible | - |
| 0x004D5E40 | winmm timeSetEvent fptc | yes | 2 | no | eligible | - |
| 0x004F80E0 | locale EnumSystemLocalesA | yes | 8 | no | skip | proto-dabi v13 S5: call site 0x4F8124 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004F8124 |
| 0x0047A1B0 | mesh CreateFrame | yes | 3 | no | eligible | - |
| 0x0047A620 | mesh CreateMeshContainer | yes | 3 | no | eligible | - |
| 0x00479290 | mesh DestroyFrame | yes | 3 | no | eligible | - |
| 0x0047A220 | mesh DestroyContainer | yes | 3 | no | eligible | - |
| 0x004D23F0 | dshow renderer | yes | 2 | no | eligible | - |
| 0x004D2410 | dshow renderer | yes | 2 | no | eligible | - |
| 0x00487BC0 | dshow renderer | yes | 2 | no | eligible | - |
| 0x004CFCF0 | dshow renderer | yes | 1 | no | eligible | - |
| 0x004D5780 | dshow renderer | yes | 12 | no | skip | proto-dabi v13 S5: call site 0x4D57AF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D57AF |
| 0x004D5860 | dshow renderer | yes | 13 | no | skip | proto-dabi v13 S5: call site 0x4D5890 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D5890 |
| 0x004D5980 | dshow renderer | yes | 13 | no | skip | proto-dabi v13 S5: call site 0x4D59B0 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D59B0 |
| 0x004D3BB0 | dshow renderer | yes | 2 | no | eligible | - |
| 0x004CFD60 | dshow renderer | yes | 5 | no | skip | proto-dabi v13 S5: call site 0x4CFD8F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFD8F |
| 0x004D30A0 | dshow renderer | yes | 3 | no | eligible | - |
| 0x004D02B0 | dshow renderer | yes | 9 | no | skip | proto-dabi v13 S5: call site 0x4D02DF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D02DF |
| 0x004CFE70 | dshow source | yes | 6 | no | skip | proto-dabi v13 S5: call site 0x4CFEA2 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFEA2 |
| 0x004CFF20 | dshow source | yes | 7 | no | skip | proto-dabi v13 S5: call site 0x4CFF52 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFF52 |
| 0x004CFFF0 | dshow source | yes | 2 | no | skip | proto-dabi v13 S5: call site 0x4D0022 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0022 |
| 0x004CFD30 | dshow source | yes | 1 | no | eligible | - |
| 0x004D2C70 | dshow IPin | yes | 8 | no | skip | proto-dabi v13 S5: call site 0x4D2CBF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D2CBF |
| 0x004D0D00 | dshow IPin | yes | 15 | no | skip | proto-dabi v13 S5: call site 0x4D0D55 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0D55 |
| 0x004D1060 | dshow IPin | yes | 1 | no | eligible | - |
| 0x004D55E0 | dshow IMemInputPin | yes | 1 | no | eligible | - |
| 0x004D5610 | dshow IMemInputPin | yes | 1 | no | eligible | - |
| 0x004D5600 | dshow IMemInputPin | yes | 1 | no | eligible | - |
| 0x004D1250 | dshow IMemInputPin | yes | 6 | no | skip | proto-dabi v13 S5: call site 0x4D129E matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D129E |
| 0x004D1310 | dshow IMemInputPin | yes | 5 | no | skip | proto-dabi v13 S5: call site 0x4D135F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D135F |
| 0x004D4730 | dshow IMemInputPin | yes | 8 | no | skip | proto-dabi v13 S5: call site 0x4D4781 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D4781 |
| 0x00402970 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x00402990 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x004D6E20 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x00402C70 | dshow IAsyncReader | yes | 13 | no | eligible | - |
| 0x00402DA0 | dshow IAsyncReader | yes | 10 | no | eligible | - |
| 0x00403030 | dshow IAsyncReader | yes | 3 | no | eligible | - |
| 0x00402EE0 | dshow IAsyncReader | yes | 11 | no | eligible | - |
| 0x00403090 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x004030C0 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x004030E0 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x00403100 | dshow IAsyncReader | yes | 2 | no | eligible | - |
| 0x004D0460 | dshow CEnumPins | yes | 4 | no | eligible | - |
| 0x004D04C0 | dshow CEnumPins | yes | 2 | no | skip | proto-dabi v13 S5: call site 0x4D04CA matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04CA |
| 0x004D04E0 | dshow CEnumPins | yes | 3 | no | skip | proto-dabi v13 S5: call site 0x4D04EC matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04EC |
| 0x004D2920 | dshow CEnumPins | yes | 7 | no | eligible | - |
| 0x004D0510 | dshow CEnumPins | yes | 2 | no | eligible | - |
| 0x004D0560 | dshow CEnumPins | yes | 4 | no | eligible | - |
| 0x004D2870 | dshow CEnumPins | yes | 4 | no | eligible | - |

## 4 U-function exceptions

| EA | producer/role | component root? | entries | closure-root | result | skip reason |
|---|---|---|---:|---|---|---|
| 0x0041389A | U-seh (5 entry) | yes | 5 | no | eligible | - |
| 0x00513B90 | U-seh (3 entry) | yes | 3 | no | eligible | - |
| 0x004BA6B0 | U-hook (17 entry) | yes | 17 | yes | skip | proto-dabi: host hook entry (@lift_host_hook) @ 0x004BA6B0 |
| 0x004BA890 | U-hook (143 entry) | yes | 143 | yes | skip | proto-dabi: host hook entry (@lift_host_hook) @ 0x004BA890 |

## Row counts from log

total rows: 8331
no|eligible: 5827
no|skip: 1172
yes|eligible: 1012
yes|skip: 320
callback rows found: 51 / 51
