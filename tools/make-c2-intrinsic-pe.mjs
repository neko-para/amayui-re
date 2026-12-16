// C2-7 lifted fixture · 合成 PE（intrinsic `_memcpy` D 根入口）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；过 tools/test/ledger.test.mjs 守卫）。
//
// roots（`--proto-dabi` 选中的 3 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000：intrinsic 单元根（专属 intrinsics 表的 `ea`）；真实 guest 体 = `xor eax,eax ; ret`
//                （fresh entry 走 D 内建入口 `lintr_entry_401000`，不会执行到这里；它只供内部边 /
//                 目标形态 —— 原 guest 根块 `bb_401000` 仍照发）
//   @ 0x401100：`mov eax,0x11223344 ; ret`（凑 closure 的第二 root）
//   @ 0x401200：`mov ebx,0x55667788 ; ret`（凑 closure 的第三 root）
// 0x401000 是 `_memcpy` 形态的单元根：运行期夹具直接调 `@g_401000`，在栈上布置
//   `[esp]=返回地址 / [esp+4]=dst / [esp+8]=src / [esp+12]=n`，覆盖 memmove 正常 / 重叠 /
//   返回地址被 dst 改写（与既有 intrinsics 契约一致）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-intrinsic-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-intrinsic-pe.mjs <out.exe>');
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

// PE 签名（按字节写；见 make-c2-state-pe.mjs / make-c2-sse-pe.mjs 的同一原因）。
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
u32(0x400, s + 0x10);    // SizeOfRawData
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

// ---- root 0x401000：intrinsic 单元根的真实 guest 体（fresh entry 不走这里）----
writeCode(0x401000, [0x31, 0xc0]); // xor eax, eax
writeCode(0x401002, [0xc3]);       // ret

// ---- root 0x401100：凑 closure ----
writeCode(0x401100, [0xb8, 0x44, 0x33, 0x22, 0x11]); // mov eax, 0x11223344
writeCode(0x401105, [0xc3]);       // ret

// ---- root 0x401200：凑 closure ----
writeCode(0x401200, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x401205, [0xc3]);       // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-intrinsic roots @ 0x401000/0x401100/0x401200)`,
);
