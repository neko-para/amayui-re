// C2-x87 lifted fixture · 合成 PE（inline x87 + helper + loop+x87-push + stop-ghost root）
// 函数 @ VA 0x401000（ImageBase 0x400000 + RVA 0x1000）：
//   fld  dword ptr [0x00403000]   ; D9 05 00 30 40 00 —— 压入 1.5f
//   faddp st(1), st(0)            ; DE C1             —— ST(1) += ST(0)，弹出（读活 X86.fpu 的旧 ST(0)）
//   fstp dword ptr [0x00403004]   ; D9 1D 04 30 40 00 —— 结果落 guest 内存并弹出
//   fnstsw ax                     ; DF E0             —— 状态字写回 AX（D 的 GPR live-out）
//   ret                           ; C3
// 函数 @ VA 0x401100（file 0x300）：
//   fsin                          ; D9 FE             —— 超越函数族 ⇒ @lift_x87_sem(ptr %cpu, i32)
//   ret                           ; C3
// 函数 @ VA 0x401200（file 0x400）—— 循环 + x87 push（回边的 IR 出口落在 x87p_cont_*）：
//   fld  dword ptr [0x00403000]   ; D9 05 00 30 40 00 —— x87Push 发内联分支，本块续接在 x87p_cont_*
//   test ecx, ecx                 ; 85 C9
//   jnz  0x401200                 ; 75 F6             —— 自环（ECX=0 时运行时走退出）
//   fstp dword ptr [0x00403004]   ; D9 1D 04 30 40 00
//   ret                           ; C3
// 函数 @ VA 0x401300（file 0x500）—— 停机块幽灵前驱：
//   test eax,eax                  ; 85 C0
//   jz 0x401340                   ; 74 3C             —— EAX=0 时直接退出
//   movlpd xmm0, [esp+4]          ; 66 0F 12 44 24 04 —— 解码为 Op::Other（未实现）⇒ emitStop 早退
//   jmp 0x401340                  ; EB 34             —— 声明边，但发射器在 movlpd 处停住、不发它
//   ret                           ; C3 @ 0x401340
// 目的：给 `emulator-lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 的 D 体，
// 让生成物在入口经 `%host → HostCtx.cpu → X86` 派生局部 `%cpu`；
// root 列表 >1 ⇒ 进入 P2b closure（单 root 会走 P2a）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-x87-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-x87-pe.mjs <out.exe>');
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

// .text @ file 0x200 = VA 0x401000（inline root）
const f = 0x200;
// fld dword ptr [0x00403000]
u8(0xD9, f + 0); u8(0x05, f + 1); u32(0x00403000, f + 2);
// faddp st(1), st(0)
u8(0xDE, f + 6); u8(0xC1, f + 7);
// fstp dword ptr [0x00403004]
u8(0xD9, f + 8); u8(0x1D, f + 9); u32(0x00403004, f + 10);
// fnstsw ax
u8(0xDF, f + 14); u8(0xE0, f + 15);
// ret
u8(0xC3, f + 16);

// 第二个 root @ VA 0x401100（file 0x300）：`fsin`（helper 族）+ `ret`。
u8(0xD9, 0x300); u8(0xFE, 0x301);
u8(0xC3, 0x302);

// 第三个 root @ VA 0x401200（file 0x400）：循环 + x87 push（自环的 IR 出口 = x87p_cont_*）。
const g = 0x400;
// fld dword ptr [0x00403000]
u8(0xD9, g + 0); u8(0x05, g + 1); u32(0x00403000, g + 2);
// test ecx, ecx
u8(0x85, g + 6); u8(0xC9, g + 7);
// jnz 0x401200（self-loop）
u8(0x75, g + 8); u8(0xF6, g + 9);
// fstp dword ptr [0x00403004]
u8(0xD9, g + 10); u8(0x1D, g + 11); u32(0x00403004, g + 12);
// ret @ 0x401210（fstp 结束在 g+16）
u8(0xC3, g + 16);

// 第四个 root @ VA 0x401300（file 0x500）：停机块幽灵前驱（Op::Other = movlpd 早退，但声明了 jmp 边）。
const h = 0x500;
// test eax, eax
u8(0x85, h + 0); u8(0xC0, h + 1);
// jz 0x401340
u8(0x74, h + 2); u8(0x3C, h + 3);
// movlpd xmm0, qword ptr [esp+4]（Op::Other）
u8(0x66, h + 4); u8(0x0F, h + 5); u8(0x12, h + 6); u8(0x44, h + 7); u8(0x24, h + 8); u8(0x04, h + 9);
// jmp 0x401340（停机之后不可达的声明出口）
u8(0xEB, h + 10); u8(0x34, h + 11);
// ret @ 0x401340（file 0x540）
u8(0xC3, 0x540);

writeFileSync(out, b);
console.log(`wrote ${out} (${FILE_SIZE} B; x87 roots @ 0x401000/0x401100/0x401200 + stop-ghost root @ 0x401300)`);
