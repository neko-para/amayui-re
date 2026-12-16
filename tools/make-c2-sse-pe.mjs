// C2-5 lifted fixture · 合成 PE（SSE D 化：gate closure-only + 对齐失败 D halt + XMM 走活 X86）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；过 tools/test/ledger.test.mjs 守卫）。
//
// root（`--proto-dabi` 选中的 5 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000：`mov ebp,0x11223344 ; movaps xmm0,[0x00403000] ; mov edi,ebp ; ret`
//                （EA=0x401005；对齐 m128 源、xmm 目的；`mov edi,ebp` 在 SSE 之后）
//   @ 0x401100：`mov ebp,0x11223344 ; cmp ecx,ecx ; movdqa [0x00403010],xmm1 ; mov edi,ebp ; ret`
//                （EA=0x401107；对齐 m128 目的、xmm 源；cmp 让当前 flags ≠ 入口 flags）
//   @ 0x401200：`mov ebp,0x11223344 ; mov ebx,0x55667788 ; cmp ecx,ecx ;
//                movdqa xmm0,[0x00403004] ; mov edi,ebp ; ret`
//                （EA=0x40120C；**未对齐** m128 源 ⇒ 对齐失败 D halt；EA 0x403004 不是 16 的倍数）
//   @ 0x401300：`mov ebp,0x11223344 ; cmp ecx,ecx ; movaps [0x00403024],xmm1 ; mov edi,ebp ; ret`
//                （EA=0x401307；**未对齐** m128 目的 ⇒ 对齐失败 D halt；EA 0x403024 不是 16 的倍数）
//   @ 0x401400：`mov ebp,0x11223344 ; movsd xmm2,[0x00403034] ; mov edi,ebp ; ret`
//                （EA=0x401405；movsd 非对齐分支：mem 源 8 B，无 16B 对齐门；高位清 0）
// 每个 root 在 SSE 之后都还有 `mov edi,ebp`（抓 `trapped_` 误置导致后续 guest 指令被静默跳过；
// halt 臂 EDI 必须保持入口哨兵）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-sse-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-sse-pe.mjs <out.exe>');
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

// ---- root 0x401000：movaps xmm0,[0x00403000]（对齐源；EA=0x401005）----
writeCode(0x401000, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401005, [0x0f, 0x28, 0x05, 0x00, 0x30, 0x40, 0x00]); // movaps xmm0, [0x403000]
writeCode(0x40100c, [0x89, 0xef]); // mov edi, ebp（SSE 后同块；trapped_ 误置会跳过）
writeCode(0x40100e, [0xc3]);       // ret

// ---- root 0x401100：cmp ecx,ecx ; movdqa [0x00403010],xmm1（对齐目的；EA=0x401107）----
writeCode(0x401100, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401105, [0x39, 0xc9]); // cmp ecx, ecx（当前 flags；ECX=0x22222222 ⇒ 0x246）
writeCode(0x401107, [0x66, 0x0f, 0x7f, 0x0d, 0x10, 0x30, 0x40, 0x00]); // movdqa [0x403010], xmm1
writeCode(0x40110f, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401111, [0xc3]);       // ret

// ---- root 0x401200：movdqa xmm0,[0x00403004]（未对齐源；EA=0x40120C）----
writeCode(0x401200, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401205, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40120a, [0x39, 0xc9]); // cmp ecx, ecx（当前 flags）
writeCode(0x40120c, [0x66, 0x0f, 0x6f, 0x05, 0x04, 0x30, 0x40, 0x00]); // movdqa xmm0, [0x403004]（未对齐）
writeCode(0x401214, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401216, [0xc3]);       // ret

// ---- root 0x401300：movaps [0x00403024],xmm1（未对齐目的；EA=0x401307）----
writeCode(0x401300, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401305, [0x39, 0xc9]); // cmp ecx, ecx（当前 flags）
writeCode(0x401307, [0x0f, 0x29, 0x0d, 0x24, 0x30, 0x40, 0x00]); // movaps [0x403024], xmm1（未对齐）
writeCode(0x40130e, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401310, [0xc3]);       // ret

// ---- root 0x401400：movsd xmm2,[0x00403034]（非对齐分支；EA=0x401405）----
writeCode(0x401400, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401405, [0xf2, 0x0f, 0x10, 0x15, 0x34, 0x30, 0x40, 0x00]); // movsd xmm2, [0x403034]
writeCode(0x40140d, [0x89, 0xef]); // mov edi, ebp
writeCode(0x40140f, [0xc3]);       // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-sse roots @ 0x401000/0x401100/0x401200/0x401300/0x401400)`,
);
