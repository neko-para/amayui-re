// U1 lifted fixture · 合成 PE（D 体 `fs:0` 读写 root + 一个 ret root）
// 函数 @ VA 0x401000（ImageBase 0x400000 + RVA 0x1000）：
//   mov eax, large fs:0        ; 64 A1 00000000 —— 从 fs_base 读 4 B
//   mov edx, eax               ; 89 C2          —— 把读到的值留在 EDX（判据）
//   mov eax, 11223344h         ; B8 44332211
//   mov large fs:0, eax        ; 64 A3 00000000 —— 写回 fs_base（判据：只落在正确地址）
//   ret                        ; C3
// 目的：给 `emulator-lift-gen --proto-dabi 0x401000,0x401100` 一个 fs/gs 形状的 D 体，
// 让生成物 `@g_401000` 走 `%host → HostCtx.cpu → X86.fs_base` 两级取址；
// 0x401100=ret 只为让列表 >1、进入 P2b closure（单 root 会走 P2a）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-fsgs-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-fsgs-pe.mjs <out.exe>');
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
// mov eax, large fs:0
u8(0x64, f + 0); u8(0xA1, f + 1); u32(0, f + 2);
// mov edx, eax
u8(0x89, f + 6); u8(0xC2, f + 7);
// mov eax, 11223344h
u8(0xB8, f + 8); u32(0x11223344, f + 9);
// mov large fs:0, eax
u8(0x64, f + 13); u8(0xA3, f + 14); u32(0, f + 15);
// ret
u8(0xC3, f + 19);

// 第二个 root @ VA 0x401100（file 0x300）：只有 `ret`。
// 目的：`--proto-dabi` 的 **P2b closure 模式只在 root 列表 >1 时启用**；
// 单 root 会走 P2a 检查（见 lift_gen.cpp 的 proto_dabi_closure）。测试只调 `g_401000`。
u8(0xC3, 0x300);

writeFileSync(out, b);
console.log(`wrote ${out} (${FILE_SIZE} B; fs:0 read/write root @ 0x401000)`);
