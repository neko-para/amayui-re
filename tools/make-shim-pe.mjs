// C2-S5 B1 lifted fixture · 合成 PE（6 个真实 kernel32 import 槽 + 6 个 `call [IAT 槽]; ret` root）
// 函数 @ VA 0x401000 + 0x100*i（ImageBase 0x400000 + RVA 0x1000 + ...）：
//   call dword ptr [<IAT 槽>]   ; FF 15 <slot_ea> —— 纯绝对 IAT 槽
//   ret                         ; C3
// 6 个 root 与 6 个 import 一一对应（模块 = KERNEL32.dll，名字见下）：
//   0x401000 GetLocaleInfoA            槽 0x402080
//   0x401100 EnterCriticalSection      槽 0x402084
//   0x401200 LeaveCriticalSection      槽 0x402088
//   0x401300 SetEvent                  槽 0x40208C
//   0x401400 InterlockedIncrement      槽 0x402090
//   0x401500 InterlockedDecrement      槽 0x402094
// 目的：给 `emulator-lift-gen --proto-dabi 0x401000,...,0x401500` 一个**真实 PE 导入表**，
// 让 `shimShellMigrated` 按 PE 名字过滤出这 6 个槽并生成 `@shim_p0_*` 壳。
// ⛔ 不能用 `add("test","Fake")` / 合成 `GenStructure` 绕过 PE 名字过滤；root 名必须真实。
// ⛔ 只**写** PE、不解节表（理由同 make-fsgs-pe.mjs：避免触发 `tools/test/ledger.test.mjs`
//    的"EA → 文件偏移只有一条路"守卫把字面量误判成第二处 PE 解析）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-shim-shell` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-shim-pe.mjs <out.exe>');
    process.exit(2);
}

const FILE_SIZE = 0xc00;
const b = Buffer.alloc(FILE_SIZE);
const u8 = (v, o) => b.writeUInt8(v, o);
const u16 = (v, o) => b.writeUInt16LE(v, o);
const u32 = (v, o) => b.writeUInt32LE(v >>> 0, o);
const ASCII = (s, o) => b.write(s, o, 'ascii');
const CSTR = (s, o) => { ASCII(s, o); u8(0, o + s.length); };

// DOS header
u16(0x5A4D, 0x00);
u32(0x40, 0x3C); // e_lfanew

// PE 签名（0x50 0x45 0x00 0x00）：按字节写（与 make-fsgs-pe.mjs 同一条理由）。
u8(0x50, 0x40);
u8(0x45, 0x41);
u8(0x00, 0x42);
u8(0x00, 0x43);

// COFF header @0x44
u16(0x014C, 0x44); // IMAGE_FILE_MACHINE_I386
u16(2, 0x46);      // NumberOfSections (.text + .rdata)
u32(0, 0x48);      // TimeDateStamp
u32(0, 0x4C);      // PointerToSymbolTable
u32(0, 0x50);      // NumberOfSymbols
u16(0xE0, 0x54);   // SizeOfOptionalHeader
u16(0x0102, 0x56); // EXECUTABLE_IMAGE | 32BIT_MACHINE

// Optional header (PE32) @0x58
const o = 0x58;
u16(0x010B, o + 0x00); // Magic
u8(0, o + 0x02);
u8(0, o + 0x03);
u32(0x200, o + 0x04);  // SizeOfCode
u32(0x400, o + 0x08);  // SizeOfInitializedData
u32(0, o + 0x0C);      // SizeOfUninitializedData
u32(0x1000, o + 0x10); // AddressOfEntryPoint
u32(0x1000, o + 0x14); // BaseOfCode
u32(0x2000, o + 0x18); // BaseOfData
u32(0x400000, o + 0x1C); // ImageBase
u32(0x1000, o + 0x20);   // SectionAlignment
u32(0x200, o + 0x24);    // FileAlignment
u16(4, o + 0x28);
u16(0, o + 0x2A);
u16(0, o + 0x2C);
u16(0, o + 0x2E);
u16(4, o + 0x30);
u16(0, o + 0x32);
u32(0, o + 0x34);        // Win32VersionValue
u32(0x3000, o + 0x38);   // SizeOfImage
u32(0x200, o + 0x3C);    // SizeOfHeaders
u32(0, o + 0x40);        // CheckSum
u16(3, o + 0x44);        // Subsystem = console
u16(0, o + 0x46);        // DllCharacteristics
u32(0x100000, o + 0x48); // SizeOfStackReserve
u32(0x1000, o + 0x4C);   // SizeOfStackCommit
u32(0x100000, o + 0x50); // SizeOfHeapReserve
u32(0x1000, o + 0x54);   // SizeOfHeapCommit
u32(0, o + 0x58);        // LoaderFlags
u32(16, o + 0x5C);       // NumberOfRvaAndSizes

// DataDirectory[1] = Import Table（RVA 0x2000，2 个描述符）
const dd = o + 0x60;
u32(0x2000, dd + 8 * 1);
u32(0x28, dd + 8 * 1 + 4);

// Section headers @ 0x58 + 0xE0 = 0x138
const s1 = 0x138;
ASCII('.text', s1);
u32(0x600, s1 + 0x08);    // VirtualSize
u32(0x1000, s1 + 0x0C);   // VirtualAddress
u32(0x600, s1 + 0x10);    // SizeOfRawData
u32(0x200, s1 + 0x14);    // PointerToRawData
u32(0, s1 + 0x18);
u32(0, s1 + 0x1C);
u16(0, s1 + 0x20);
u16(0, s1 + 0x22);
u32(0x60000020, s1 + 0x24); // CODE | EXECUTE | READ

const s2 = s1 + 40;
ASCII('.rdata', s2);
u32(0x400, s2 + 0x08);    // VirtualSize
u32(0x2000, s2 + 0x0C);   // VirtualAddress
u32(0x400, s2 + 0x10);    // SizeOfRawData
u32(0x800, s2 + 0x14);    // PointerToRawData
u32(0, s2 + 0x18);
u32(0, s2 + 0x1C);
u16(0, s2 + 0x20);
u16(0, s2 + 0x22);
u32(0x40000040, s2 + 0x24); // INITIALIZED_DATA | READ

// 6 imports（顺序 = `PeImage::imports` 顺序 = root 顺序）
const IMPORTS = [
    'GetLocaleInfoA',
    'EnterCriticalSection',
    'LeaveCriticalSection',
    'SetEvent',
    'InterlockedIncrement',
    'InterlockedDecrement',
];
const BASE = 0x400000;
const IAT_RVA = 0x2080;
const THUNK_RVA = 0x2040;
const HINT_RVA = 0x2100;
const MODULE_RVA = 0x20C0;

// .text @ file 0x200 = VA 0x401000：6 个 root（覆盖到 0x401600），各 `call dword ptr [0x402080 + 4*i] ; ret`
for (let i = 0; i < IMPORTS.length; ++i) {
    const f = 0x200 + 0x100 * i;
    const slot = BASE + IAT_RVA + 4 * i;
    u8(0xFF, f + 0);
    u8(0x15, f + 1);
    u32(slot, f + 2);
    u8(0xC3, f + 6);
}

// 导入描述符 @ RVA 0x2000（file 0x800）：一个 KERNEL32.dll + 0 终止描述符
const d = 0x800;
u32(THUNK_RVA, d + 0);   // OriginalFirstThunk
u32(0, d + 4);           // TimeDateStamp
u32(0, d + 8);           // ForwarderChain
u32(MODULE_RVA, d + 12); // Name
u32(IAT_RVA, d + 16);    // FirstThunk
// null 描述符：文件已是全 0

// OriginalFirstThunk @ RVA 0x2040（file 0x840）
for (let i = 0; i < IMPORTS.length; ++i) u32(HINT_RVA + 0x20 * i, 0x840 + 4 * i);
// FirstThunk / IAT @ RVA 0x2080（file 0x880）
for (let i = 0; i < IMPORTS.length; ++i) u32(HINT_RVA + 0x20 * i, 0x880 + 4 * i);

// 模块名 + hint/name 表（file 0x8C0 = RVA 0x20C0 / file 0x900 = RVA 0x2100）
CSTR('KERNEL32.dll', 0x8C0);
for (let i = 0; i < IMPORTS.length; ++i) {
    const h = 0x900 + 0x20 * i;
    u16(0, h); // hint
    CSTR(IMPORTS[i], h + 2);
}

writeFileSync(out, b);
console.log(`wrote ${out} (${FILE_SIZE} B; 6 KERNEL32 imports + call-slot roots @ 0x401000..0x401500)`);
