// C2-4 lifted fixture · 合成 PE（atomic RMW D 化：gate closure-only + RMW 前 D halt）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；过 tools/test/ledger.test.mjs 守卫）。
//
// root（`--proto-dabi` 选中的 4 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000：`lock xadd [0x00403000], esi`（EA=0x40100F；mem += esi；无 cmp，flags 由 RMW 写）
//   @ 0x401100：`xchg [0x00403004], esi`（EA=0x40110F；隐式 lock；互换 mem/esi；不改 flags）
//   @ 0x401200：`lock cmpxchg [0x00403008], esi`（EA=0x40120F；等/不等两臂 + C2-2 canonical）
//   @ 0x401300：`cmp ecx,ecx ; lock or [0x0040300C], esi`（EA=0x401311；gate 前有 lazy flags，
//                冷块 EFLAGS 必须是当前 0x246，不是入口 0x202）
// 每个 root 在原子指令之后都还有 `mov edi,ebp` / `mov ebx,esi` / `ret`（抓 trapped_ 误置
// 导致后续 guest 指令被静默跳过；halt 臂 EDI 必须保持入口哨兵）。
// 全部指令都是 `guestAtomicKindOf` 命中的形态（⛔ 不在这里另写分类器）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-atomic-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-atomic-pe.mjs <out.exe>');
    process.exit(2);
}

const FILE_SIZE = 0x1200;
const b = Buffer.alloc(FILE_SIZE);
const u8 = (v, o) => b.writeUInt8(v, o);
const u16 = (v, o) => b.writeUInt16LE(v, o);
const u32 = (v, o) => b.writeUInt32LE(v >>> 0, o);

// DOS header
u16(0x5A4D, 0x00);
u32(0x40, 0x3C); // e_lfanew

// PE 签名（按字节写；见 make-c2-state-pe.mjs 的同一原因）。
u8(0x50, 0x40);
u8(0x45, 0x41);
u8(0x00, 0x42);
u8(0x00, 0x43);

// COFF header @0x44
u16(0x014C, 0x44); // IMAGE_FILE_MACHINE_I386
u16(1, 0x46);      // NumberOfSections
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
u32(0x1000, o + 0x04); // SizeOfCode
u32(0, o + 0x08);      // SizeOfInitializedData
u32(0, o + 0x0C);      // SizeOfUninitializedData
u32(0x1000, o + 0x10); // AddressOfEntryPoint
u32(0x1000, o + 0x14); // BaseOfCode
u32(0, o + 0x18);      // BaseOfData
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
u32(0x2000, o + 0x38);   // SizeOfImage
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

// Section header @ 0x58 + 0xE0 = 0x138
const s = 0x138;
b.write('.text', s, 'ascii');
u32(0x1000, s + 0x08);   // VirtualSize
u32(0x1000, s + 0x0C);   // VirtualAddress
u32(0x1000, s + 0x10);   // SizeOfRawData
u32(0x200, s + 0x14);    // PointerToRawData
u32(0, s + 0x18);        // PointerToRelocations
u32(0, s + 0x1C);        // PointerToLinenumbers
u16(0, s + 0x20);
u16(0, s + 0x22);
u32(0x60000020, s + 0x24); // CODE | EXECUTE | READ

// .text @ file 0x200 = VA 0x401000（每条指令按 VA 显式落字节）
const writeCode = (va, bytes) => {
    const off = 0x200 + (va - 0x401000);
    for (let i = 0; i < bytes.length; i += 1) b[off + i] = bytes[i];
};

// ---- root 0x401000：lock xadd [0x00403000], esi（EA=0x40100F）----
writeCode(0x401000, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401005, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40100a, [0xbe, 0x03, 0x00, 0x00, 0x00]); // mov esi, 3
writeCode(0x40100f, [0xf0, 0x0f, 0xc1, 0x35, 0x00, 0x30, 0x40, 0x00]); // lock xadd [0x403000], esi
writeCode(0x401017, [0x89, 0xef]); // mov edi, ebp（原子后同块；trapped_ 误置会跳过）
writeCode(0x401019, [0x89, 0xf3]); // mov ebx, esi（RMW 结果 = 旧 mem）
writeCode(0x40101b, [0xc3]);       // ret

// ---- root 0x401100：xchg [0x00403004], esi（EA=0x40110F）----
writeCode(0x401100, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401105, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40110a, [0xbe, 0xbe, 0xba, 0xfe, 0xca]); // mov esi, 0xCAFEBABE
writeCode(0x40110f, [0x87, 0x35, 0x04, 0x30, 0x40, 0x00]); // xchg [0x403004], esi（隐式 lock）
writeCode(0x401115, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401117, [0x89, 0xf3]); // mov ebx, esi（RMW 结果 = 旧 mem）
writeCode(0x401119, [0xc3]);       // ret

// ---- root 0x401200：lock cmpxchg [0x00403008], esi（EA=0x40120F）----
writeCode(0x401200, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401205, [0xb8, 0x00, 0x01, 0x00, 0x00]); // mov eax, 0x100
writeCode(0x40120a, [0xbe, 0x00, 0x02, 0x00, 0x00]); // mov esi, 0x200
writeCode(0x40120f, [0xf0, 0x0f, 0xb1, 0x35, 0x08, 0x30, 0x40, 0x00]); // lock cmpxchg [0x403008], esi
writeCode(0x401217, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401219, [0x89, 0xc3]); // mov ebx, eax（等臂 0x100 / 不等臂 DST）
writeCode(0x40121b, [0xc3]);       // ret

// ---- root 0x401300：cmp ecx,ecx ; lock or [0x0040300C], esi（EA=0x401311）----
writeCode(0x401300, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401305, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40130a, [0x39, 0xc9]); // cmp ecx, ecx（lazy flags 当前值；ECX=0x22222222 ⇒ ZF=1/PF=1）
writeCode(0x40130c, [0xbe, 0x01, 0x00, 0x00, 0x00]); // mov esi, 1
writeCode(0x401311, [0xf0, 0x09, 0x35, 0x0c, 0x30, 0x40, 0x00]); // lock or [0x40300C], esi
writeCode(0x401318, [0x89, 0xef]); // mov edi, ebp
writeCode(0x40131a, [0x89, 0xf3]); // mov ebx, esi
writeCode(0x40131c, [0xc3]);       // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-atomic roots @ 0x401000/0x401100/0x401200/0x401300)`,
);
