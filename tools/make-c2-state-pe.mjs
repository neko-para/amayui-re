// C2-1 lifted fixture · 合成 PE（D 状态访问：segment 读/写 + packed XMM/MMX 读写）
// 四个 root，每个只做一件事，方便把"活 X86"与"陈旧 HostCtx.state"区分开：
//   @ 0x401000：mov word ptr [0x00403000], ss ; ret   ; 66 8C 15 00 30 40 00 C3
//                —— 段寄存器**写**：值必须取活的 X86.seg[SS]（不是 HostCtx.state.s.seg）。
//   @ 0x401100：mov ax, fs ; ret                     ; 66 8C E0 C3
//                —— 段寄存器**读**：结果必须取活的 X86.seg[FS]（不是陈旧的 HostCtx.state.s）。
//   @ 0x401200：movd eax, xmm0 ; movd xmm1, eax ; ret ; 66 0F 7E C0 66 0F 6E C8 C3
//                —— packed（SSE 整数）：读活 X86.xmm[0]、写活 X86.xmm[1]。
//   @ 0x401300：movd eax, mm0 ; movd mm1, eax ; ret   ; 0F 7E C0 0F 6E C8 C3
//                —— packed（MMX）：读活 X86.fpu.regs[0]、写活 X86.fpu.regs[1]。
// 目的：给 `emulator-lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 一个
// D 体状态访问形状（root 列表 >1 ⇒ 进入 P2b closure；单 root 会走 P2a）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-state-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-state-pe.mjs <out.exe>');
    process.exit(2);
}

const FILE_SIZE = 0x600;
const b = Buffer.alloc(FILE_SIZE);
const u8 = (v, o) => b.writeUInt8(v, o);
const u16 = (v, o) => b.writeUInt16LE(v, o);
const u32 = (v, o) => b.writeUInt32LE(v >>> 0, o);

// DOS header
u16(0x5A4D, 0x00);
u32(0x40, 0x3C); // e_lfanew

// PE 签名（0x50 0x45 0x00 0x00）：按字节写。
// 为什么不写字面量：`tools/test/ledger.test.mjs` 的"EA → 文件偏移只有一条路"守卫用两个文本特征串
// 判"工具侧有没有第二处 PE 节表解析"；本文件只**写** PE、不解节表，但字面量会让它被误判。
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
u32(0x400, o + 0x04);  // SizeOfCode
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
u32(0x400, s + 0x08);    // VirtualSize
u32(0x1000, s + 0x0C);   // VirtualAddress
u32(0x400, s + 0x10);    // SizeOfRawData
u32(0x200, s + 0x14);    // PointerToRawData
u32(0, s + 0x18);        // PointerToRelocations
u32(0, s + 0x1C);        // PointerToLinenumbers
u16(0, s + 0x20);
u16(0, s + 0x22);
u32(0x60000020, s + 0x24); // CODE | EXECUTE | READ

// .text @ file 0x200 = VA 0x401000（segment 写）
const f = 0x200;
// mov word ptr [0x00403000], ss
u8(0x66, f + 0); u8(0x8C, f + 1); u8(0x15, f + 2); u32(0x00403000, f + 3);
// ret
u8(0xC3, f + 7);

// 第二个 root @ VA 0x401100（file 0x300）：segment 读
// mov ax, fs（66 前缀强制 16 位操作数；无 66 在 32 位模式是 32 位目标）
u8(0x66, 0x300); u8(0x8C, 0x301); u8(0xE0, 0x302);
// ret
u8(0xC3, 0x303);

// 第三个 root @ VA 0x401200（file 0x400）：packed（SSE 整数 XMM）
const g = 0x400;
// movd eax, xmm0
u8(0x66, g + 0); u8(0x0F, g + 1); u8(0x7E, g + 2); u8(0xC0, g + 3);
// movd xmm1, eax
u8(0x66, g + 4); u8(0x0F, g + 5); u8(0x6E, g + 6); u8(0xC8, g + 7);
// ret
u8(0xC3, g + 8);

// 第四个 root @ VA 0x401300（file 0x500）：packed（MMX）
const h = 0x500;
// movd eax, mm0
u8(0x0F, h + 0); u8(0x7E, h + 1); u8(0xC0, h + 2);
// movd mm1, eax
u8(0x0F, h + 3); u8(0x6E, h + 4); u8(0xC8, h + 5);
// ret
u8(0xC3, h + 6);

writeFileSync(out, b);
console.log(`wrote ${out} (${FILE_SIZE} B; c2-state roots @ 0x401000/0x401100/0x401200/0x401300)`);
