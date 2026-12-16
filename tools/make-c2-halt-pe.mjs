// C2-3 lifted fixture · 合成 PE（D halt 出口 + div/idiv D 化）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；过 tools/test/ledger.test.mjs 守卫）。
//
// root（`--proto-dabi` 选中的 6 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000：正常 32 位 `div ecx`（商 14 / 余 2），`cmp ecx,ecx` 后 flags 应原样保留；
//                div 之后同块还有 `mov edi,ebp` / `mov ebx,eax`（抓 trapped_ 误置导致后续跳过）。
//   @ 0x401100：正常 32 位 `idiv ecx`（-100 / 7 ⇒ 商 -14 / 余 -2；cdq 写 EDX）；div 后同块还有指令。
//   @ 0x401200：除零 #DE（`div ecx`, ECX=0）⇒ D halt @ 0x401215，kind=5（kLiftStopDivZero）。
//   @ 0x401300：`div` 商溢出 #DE（EDX:EAX=1:0 / 1）⇒ D halt @ 0x40131B，kind=6（kLiftStopDivOverflow）。
//   @ 0x401400：`idiv` 的 MIN/-1（EDX:EAX=0x80000000:0 / -1）⇒ D halt @ 0x401418，
//                kind=7（kLiftStopIdivOverflow）。
//   @ 0x401500：`idiv` 商溢出（EDX:EAX=0:0x80000000 / 1）⇒ D halt @ 0x401518，kind=7。
// 每一个 halt root 的 #DE 站点之后都留了 `mov edi,ebp` / `ret`（若被误当正常臂继续会改变 EDI）。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-halt-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-halt-pe.mjs <out.exe>');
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

// ---- root 0x401000：正常 div32（商/余 + flags 保留 + div 后同块继续执行）----
writeCode(0x401000, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401005, [0xb8, 0x64, 0x00, 0x00, 0x00]); // mov eax, 100
writeCode(0x40100a, [0x31, 0xd2]); // xor edx, edx
writeCode(0x40100c, [0xb9, 0x07, 0x00, 0x00, 0x00]); // mov ecx, 7
writeCode(0x401011, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x401013, [0xf7, 0xf1]); // div ecx（EA=0x401013）
writeCode(0x401015, [0x89, 0xef]); // mov edi, ebp（div 之后同块；trapped_ 误置会跳过）
writeCode(0x401017, [0x89, 0xc3]); // mov ebx, eax（同上）
writeCode(0x401019, [0xc3]);       // ret

// ---- root 0x401100：正常 idiv32（商/余 + flags 保留 + idiv 后同块继续执行）----
writeCode(0x401100, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401105, [0xb8, 0x9c, 0xff, 0xff, 0xff]); // mov eax, -100
writeCode(0x40110a, [0x99]); // cdq（EDX = sign(EAX) = -1）
writeCode(0x40110b, [0xb9, 0x07, 0x00, 0x00, 0x00]); // mov ecx, 7
writeCode(0x401110, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x401112, [0xf7, 0xf9]); // idiv ecx（EA=0x401112）
writeCode(0x401114, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401116, [0x89, 0xc3]); // mov ebx, eax
writeCode(0x401118, [0xc3]);       // ret

// ---- root 0x401200：除零 #DE（div ecx, ECX=0）----
writeCode(0x401200, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401205, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40120a, [0xb8, 0x64, 0x00, 0x00, 0x00]); // mov eax, 100
writeCode(0x40120f, [0x31, 0xd2]); // xor edx, edx
writeCode(0x401211, [0x31, 0xc9]); // xor ecx, ecx
writeCode(0x401213, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x401215, [0xf7, 0xf1]); // div ecx（EA=0x401215，零除）
writeCode(0x401217, [0x89, 0xef]); // mov edi, ebp（halt 后不可达）
writeCode(0x401219, [0xc3]);       // ret

// ---- root 0x401300：div 商溢出 #DE（EDX:EAX=1:0 / 1）----
writeCode(0x401300, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401305, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40130a, [0xb8, 0x00, 0x00, 0x00, 0x00]); // mov eax, 0
writeCode(0x40130f, [0xba, 0x01, 0x00, 0x00, 0x00]); // mov edx, 1
writeCode(0x401314, [0xb9, 0x01, 0x00, 0x00, 0x00]); // mov ecx, 1
writeCode(0x401319, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x40131b, [0xf7, 0xf1]); // div ecx（EA=0x40131B，商溢出）
writeCode(0x40131d, [0x89, 0xef]); // mov edi, ebp
writeCode(0x40131f, [0xc3]);       // ret

// ---- root 0x401400：idiv 的 MIN/-1 #DE（EDX:EAX=0x80000000:0 / -1）----
writeCode(0x401400, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401405, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40140a, [0x31, 0xc0]); // xor eax, eax
writeCode(0x40140c, [0xba, 0x00, 0x00, 0x00, 0x80]); // mov edx, 0x80000000
writeCode(0x401411, [0xb9, 0xff, 0xff, 0xff, 0xff]); // mov ecx, -1
writeCode(0x401416, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x401418, [0xf7, 0xf9]); // idiv ecx（EA=0x401418，MIN/-1）
writeCode(0x40141a, [0x89, 0xef]); // mov edi, ebp
writeCode(0x40141c, [0xc3]);       // ret

// ---- root 0x401500：idiv 商溢出 #DE（EDX:EAX=0:0x80000000 / 1）----
writeCode(0x401500, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401505, [0xbb, 0x88, 0x77, 0x66, 0x55]); // mov ebx, 0x55667788
writeCode(0x40150a, [0xb8, 0x00, 0x00, 0x00, 0x80]); // mov eax, 0x80000000
writeCode(0x40150f, [0x31, 0xd2]); // xor edx, edx
writeCode(0x401511, [0xb9, 0x01, 0x00, 0x00, 0x00]); // mov ecx, 1
writeCode(0x401516, [0x39, 0xc9]); // cmp ecx, ecx
writeCode(0x401518, [0xf7, 0xf9]); // idiv ecx（EA=0x401518，商溢出）
writeCode(0x40151a, [0x89, 0xef]); // mov edi, ebp
writeCode(0x40151c, [0xc3]);       // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-halt roots @ 0x401000/0x401100/0x401200/0x401300/0x401400/0x401500)`,
);
