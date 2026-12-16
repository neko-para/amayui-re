// C2-6 lifted fixture · 合成 PE（D→D call live-in：canonical 触碰之后的 9 槽当前值）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；领 `tools/test/ledger.test.mjs` 守卫）。
//
// root（`--proto-dabi` 选中的 3 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000 = A1：mov ebp,0x11223344 ; rep movsd ; call 0x401100 ; ret
//                —— 同块先 `rep movsd`（D 体 `syncBeforeHostCall` 9 槽写 canonical + `@lift_proto_rep_bulk`
//                   + `st_done` 9 槽 reload），再 `call` 另一个 D root B。
//                   旧生成器在此站点命中 `D-D site in bb_401000 touches canonical before the call`；
//                   新判据只要求 9 槽 live-in 是当前值 ⇒ `loadReg` 返回 rep 之后的 ECX/ESI/EDI 与
//                   本块写的 EBP，不是入口旧值。
//   @ 0x401100 = B：mov eax,[esp] ; mov ebx,esi ; mov edx,edi ; mov edi,ebp ; ret
//                —— 被调 D root。`mov eax,[esp]` 读 A 的 call 压入的返回地址；其余三条把收到的
//                   live-in（ESI/EDI/EBP）写进 A 能观察到的输出槽。B 不写 flags。
//   @ 0x401200 = A2：mov ebp,0x55667788 ; shl dword ptr [0x403300],cl ; call 0x401100 ; ret
//                —— 同块 C2-2 invalidate 形态（mem-dest shift + 寄存器计数：spill→invalidate→reload）
//                   之后再 `call` B。EBP 当前值与 EFLAGS 当前值（shl 的结果）都必须传到 B；
//                   入口哨兵 / 入口 flags 若被顶替会被运行期断言抓住。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-dcall-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-dcall-pe.mjs <out.exe>');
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

// .text @ file 0x200 = VA 0x401000（每条指令按 VA 显式落字节）
const writeCode = (va, bytes) => {
    const off = 0x200 + (va - 0x401000);
    for (let i = 0; i < bytes.length; i += 1) b[off + i] = bytes[i];
};

// ---- root 0x401000 = A1：rep movsd 触碰 canonical 后 call B ----
writeCode(0x401000, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401005, [0xf3, 0xa5]); // rep movsd（ECX=count, ESI=src, EDI=dst）
// call 0x401100（next = 0x40100C；rel32 = 0x401100 - 0x40100C = 0xF4）
writeCode(0x401007, [0xe8, 0xf4, 0x00, 0x00, 0x00]);
writeCode(0x40100c, [0xc3]); // ret

// ---- root 0x401100 = B：被调 D root，捕获 A 的 call 现场 ----
writeCode(0x401100, [0x8b, 0x04, 0x24]); // mov eax, [esp]（A 压入的返回地址）
writeCode(0x401103, [0x89, 0xf3]); // mov ebx, esi（收到的 live-in）
writeCode(0x401105, [0x89, 0xfa]); // mov edx, edi
writeCode(0x401107, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401109, [0xc3]); // ret

// ---- root 0x401200 = A2：C2-2 invalidate（shl [mem],cl）后 call B ----
writeCode(0x401200, [0xbd, 0x88, 0x77, 0x66, 0x55]); // mov ebp, 0x55667788
writeCode(0x401205, [0xd3, 0x25, 0x00, 0x33, 0x40, 0x00]); // shl dword ptr [0x403300], cl
// call 0x401100（next = 0x401210；rel32 = 0x401100 - 0x401210 = -0x110 = 0xFFFFFEF0）
writeCode(0x40120b, [0xe8, 0xf0, 0xfe, 0xff, 0xff]);
writeCode(0x401210, [0xc3]); // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-dcall roots A1 @ 0x401000 / B @ 0x401100 / A2 @ 0x401200)`,
);
