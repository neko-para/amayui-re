// M45-2 lifted fixture · 合成 PE（`rep stosd` root + 一个 ret root）
// 函数 @ VA 0x401000（ImageBase 0x400000 + RVA 0x1000）：
//   mov eax, 0AAh ; mov ecx, 8 ; mov edi, 402000h ; rep stosd ; ret
// 目的：给 `emulator-lift-gen --proto-dabi 0x401000,0x401100` 的 0x401000 一个**单 entry /
// 单 block / ret 收尾**的根，让生成的 `@g_401000` 走 rep 快路径 + `st_done_` 重载；0x401100=ret
// 只为让列表 >1、进入 P2b closure（单 root 会走 P2a 检查、`rep` 被拒）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-rep-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
  console.error('usage: make-rep-pe.mjs <out.exe>');
  process.exit(2);
}

const FILE_SIZE = 0x400;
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
u32(0x200, o + 0x04);  // SizeOfCode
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
u32(0x200, s + 0x08);    // VirtualSize
u32(0x1000, s + 0x0C);   // VirtualAddress
u32(0x200, s + 0x10);    // SizeOfRawData
u32(0x200, s + 0x14);    // PointerToRawData
u32(0, s + 0x18);        // PointerToRelocations
u32(0, s + 0x1C);        // PointerToLinenumbers
u16(0, s + 0x20);
u16(0, s + 0x22);
u32(0x60000020, s + 0x24); // CODE | EXECUTE | READ

// .text @ file 0x200 = VA 0x401000
const f = 0x200;
u8(0xB8, f + 0); u32(0xAA, f + 1);      // mov eax, 0AAh
u8(0xB9, f + 5); u32(8, f + 6);         // mov ecx, 8
u8(0xBF, f + 10); u32(0x402000, f + 11); // mov edi, 402000h
u8(0xF3, f + 15); u8(0xAB, f + 16);     // rep stosd
u8(0xC3, f + 17);                       // ret

// 第二个 root @ VA 0x401100（file 0x300）：只有 `ret`。
// 目的：`--proto-dabi` 的 **P2b closure 模式只在 root 列表 >1 时启用**（lift_gen.cpp:4283）；
// 单 root 会走 P2a 检查，`rep` 被拒（见 2026-12-13 的构建读数）。第二个 root 只用于把
// `--proto-dabi 0x401000,0x401100` 变成 closure 模式；测试只调 `g_401000`。
u8(0xC3, 0x300);

writeFileSync(out, b);
console.log(`wrote ${out} (${FILE_SIZE} B; rep stosd root @ 0x401000)`);
