// C2-2 lifted fixture · 合成 PE（D mid-block canonical：cmpxchg + mem-dest shift/shld + scas/cmps）
// 逐字节写 PE（PE 签名按字节写 / 无第二处 PE 节表解析；领 `tools/test/ledger.test.mjs` 守卫）。
//
// root（`--proto-dabi` 选中的 13 个，root 数 > 1 ⇒ P2b closure）：
//   @ 0x401000：test ecx,ecx ; jne .B ; mov ebp,0x11223344 ; jmp .J ; .B: mov ebp,0x55667788 ;
//                .J: cmpxchg [0x00403000], edx ; jmp .N ; .N: mov edi,ebp ; ret
//                —— 非 lock 32 位 cmpxchg [mem],reg；EBP 经前驱/phi 带到含 invalidate 的块，
//                   invalidate 后的下一块读 EBP（P0-1 多块 stale 反证）。
//   @ 0x401100：cmpxchg byte ptr [0x00403010], dl ; mov edi,ebp ; ret
//                —— 8 位 cmpxchg：不等臂 EAX 低字节 ← DST、高 24 位保留；等/不等两臂 + flags。
//   @ 0x401200：shl dword ptr [0x00403020], cl ; mov edi,ebp ; ret
//                —— mem-dest shift + 寄存器计数（C2-2 删掉的 latent 门之一）。
//   @ 0x401300：shld dword ptr [0x00403030], edx, cl ;
//                shrd dword ptr [0x00403034], edx, cl ; mov edi,ebp ; ret
//                —— mem-dest shld/shrd + 寄存器计数（同一个 root 里连续两个 invalidate 站点）。
//                ★ 源=EDX、计数=CL 是**两个不同值**（EDX≠CL）⇒ 抓 `emitShldShrd` 把 op1 同时当
//                  src/count 的既有缺陷。
//   @ 0x401400：test ebx,ebx ; jne .B ; mov ebp,0x88776655 ; jmp .J ; .B: mov ebp,0xCCBBAA99 ;
//                .J: repne scasb ; jmp .N ; .N: mov edx,ebp ; ret
//                —— `_strrchr` 形状：repne scasb 之后下一块读 EBP（closure register lost 的 P0 反证）；
//                   出口 flags 保持 scas 的（不再用 `test edx,edx` 弄死）。
//   @ 0x401600：repne cmpsb ; mov edx,ebp ; ret
//                —— scas/cmps 共用的 D invalidate 路径（cmps 侧：ECX/ESI/EDI；出口 flags 保持 cmps 的）。
//   @ 0x401700：mov ebp,0x44332211 ; repne scasb ; mov edx,ebp ; ret
//                —— 同一个 guest 块里写 EBP → scas invalidate → 立刻读 EBP；旧 D 体在这里的点名
//                   失败是 `closure register value lost`（_strrchr 的 fail 面）。
//   @ 0x401800：repe scasb ; ret
//                —— F3 `repe`（repe scasb）必须先被 decoder 认成 rep=0xF3（否则 ECX 不减）；
//                   多元素由运行时字符串给出（相等继续、不等提前停）。
//   @ 0x401900：repe cmpsb ; ret
//                —— F3 `repe cmpsb`（cmps 侧）。
//   @ 0x401A00：cmp eax,eax ; repne scasb ; setnz al ; ret
//                —— scas 后 flags 仍活：前驱同块 cmp 写 flags（旧 read=0 会把它 kill 成 Poison），
//                   scas 条件写 flags，setnz 读 ZF，ret 让 flags 继续活到出口。
//   @ 0x401B00：cmp eax,eax ; repe cmpsb ; setnz dl ; ret
//                —— cmps 后 flags 仍活（同上，F3 repe cmpsb）。
//   @ 0x401C00：shld dword ptr [0x00403050], edx, 4 ;
//                shrd dword ptr [0x00403054], edx, 4 ; ret
//                —— imm-count 形态（src=EDX 与 count=4 不同；非 0 ⇒ 无条件写）。
//   @ 0x401D00：test eax,eax ; shld dword ptr [0x00403058], edx, 0 ; ret
//                —— imm-count 0 早退（不写内存、不写 flags；flags 仍活 ⇒ flagsWriteMaskOf 必须看 op2）。
// 未选中为 D root（只用于 probe 演示 atomic skip）：
//   @ 0x401500：lock cmpxchg dword ptr [0x00403040], edx ; ret
//                —— 仍是 `guestAtomicKindOf` 的 atomic 桶（C2-4 范围），⛔ 不作为本夹具 D root。
// ⛔ 不是产品执行源；只由 CMake 的 `lift-proto-c2-midblock-lifted` 自定义命令生成。
import { writeFileSync } from 'node:fs';

const out = process.argv[2];
if (!out) {
    console.error('usage: make-c2-midblock-pe.mjs <out.exe>');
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

// ---- root 0x401000：32 位非 lock cmpxchg [mem], edx（phi + invalidate + 下一块读 EBP）----
writeCode(0x401000, [0x85, 0xc9]); // test ecx, ecx
writeCode(0x401002, [0x75, 0x07]); // jne 0x40100B
writeCode(0x401004, [0xbd, 0x44, 0x33, 0x22, 0x11]); // mov ebp, 0x11223344
writeCode(0x401009, [0xeb, 0x05]); // jmp 0x401010
writeCode(0x40100b, [0xbd, 0x88, 0x77, 0x66, 0x55]); // mov ebp, 0x55667788
writeCode(0x401010, [0x0f, 0xb1, 0x15, 0x00, 0x30, 0x40, 0x00]); // cmpxchg [0x403000], edx
writeCode(0x401017, [0xeb, 0x07]); // jmp 0x401020
for (let a = 0x401019; a < 0x401020; a += 1) writeCode(a, [0x90]);
writeCode(0x401020, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401022, [0xc3]); // ret

// ---- root 0x401100：8 位非 lock cmpxchg byte [mem], dl ----
writeCode(0x401100, [0x0f, 0xb0, 0x15, 0x10, 0x30, 0x40, 0x00]); // cmpxchg byte [0x403010], dl
writeCode(0x401107, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401109, [0xc3]); // ret

// ---- root 0x401200：mem-dest shift + 寄存器计数（shl [mem], cl）----
writeCode(0x401200, [0xd3, 0x25, 0x20, 0x30, 0x40, 0x00]); // shl dword [0x403020], cl
writeCode(0x401206, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401208, [0xc3]); // ret

// ---- root 0x401300：mem-dest shld/shrd + 寄存器计数（src=EDX，count=CL）----
writeCode(0x401300, [0x0f, 0xa5, 0x15, 0x30, 0x30, 0x40, 0x00]); // shld [0x403030], edx, cl
writeCode(0x401307, [0x0f, 0xad, 0x15, 0x34, 0x30, 0x40, 0x00]); // shrd [0x403034], edx, cl
writeCode(0x40130e, [0x89, 0xef]); // mov edi, ebp
writeCode(0x401310, [0xc3]); // ret

// ---- root 0x401400：repne scasb（phi + invalidate + 下一块读 EBP）----
writeCode(0x401400, [0x85, 0xdb]); // test ebx, ebx
writeCode(0x401402, [0x75, 0x07]); // jne 0x40140B
writeCode(0x401404, [0xbd, 0x55, 0x66, 0x77, 0x88]); // mov ebp, 0x88776655
writeCode(0x401409, [0xeb, 0x05]); // jmp 0x401410
writeCode(0x40140b, [0xbd, 0x99, 0xaa, 0xbb, 0xcc]); // mov ebp, 0xCCBBAA99
writeCode(0x401410, [0xf2, 0xae]); // repne scasb
writeCode(0x401412, [0xeb, 0x0c]); // jmp 0x401420
for (let a = 0x401414; a < 0x401420; a += 1) writeCode(a, [0x90]);
writeCode(0x401420, [0x89, 0xea]); // mov edx, ebp
writeCode(0x401422, [0xc3]); // ret（flags 保持 scas 的，活到出口）

// ---- root 0x401500：lock cmpxchg [mem], edx（仅 probe 演示：仍归 atomic 桶，⛔ 不作为 D root）----
writeCode(0x401500, [0xf0, 0x0f, 0xb1, 0x15, 0x40, 0x30, 0x40, 0x00]); // lock cmpxchg [0x403040], edx
writeCode(0x401508, [0xc3]); // ret

// ---- root 0x401600：repne cmpsb（scas/cmps 共用 D invalidate 路径的 cmps 侧）----
writeCode(0x401600, [0xf2, 0xa6]); // repne cmpsb
writeCode(0x401602, [0x89, 0xea]); // mov edx, ebp
writeCode(0x401604, [0xc3]); // ret（flags 保持 cmps 的，活到出口）

// ---- root 0x401700：同块写 EBP → repne scasb invalidate → 立刻读 EBP（closure register lost 红面）----
writeCode(0x401700, [0xbd, 0x11, 0x22, 0x33, 0x44]); // mov ebp, 0x44332211
writeCode(0x401705, [0xf2, 0xae]); // repne scasb
writeCode(0x401707, [0x89, 0xea]); // mov edx, ebp
writeCode(0x401709, [0xc3]); // ret（flags 保持 scas 的，活到出口）

// ---- root 0x401800：F3 repe scasb（decoder repe 识别；多元素）----
writeCode(0x401800, [0xf3, 0xae]); // repe scasb
writeCode(0x401802, [0xc3]); // ret

// ---- root 0x401900：F3 repe cmpsb（decoder repe 识别；多元素）----
writeCode(0x401900, [0xf3, 0xa6]); // repe cmpsb
writeCode(0x401902, [0xc3]); // ret

// ---- root 0x401A00：cmp 先写 flags → repne scasb 条件写 → setnz 读 ZF（flags 仍活）----
writeCode(0x401a00, [0x39, 0xc0]); // cmp eax, eax
writeCode(0x401a02, [0xf2, 0xae]); // repne scasb
writeCode(0x401a04, [0x0f, 0x95, 0xc0]); // setnz al
writeCode(0x401a07, [0xc3]); // ret

// ---- root 0x401B00：cmp 先写 flags → repe cmpsb 条件写 → setnz 读 ZF（flags 仍活）----
writeCode(0x401b00, [0x39, 0xc0]); // cmp eax, eax
writeCode(0x401b02, [0xf3, 0xa6]); // repe cmpsb
writeCode(0x401b04, [0x0f, 0x95, 0xc2]); // setnz dl
writeCode(0x401b07, [0xc3]); // ret

// ---- root 0x401C00：mem-dest shld/shrd + imm count（src=EDX，count=4，非 0 无条件写）----
writeCode(0x401c00, [0x0f, 0xa4, 0x15, 0x50, 0x30, 0x40, 0x00, 0x04]); // shld [0x403050], edx, 4
writeCode(0x401c08, [0x0f, 0xac, 0x15, 0x54, 0x30, 0x40, 0x00, 0x04]); // shrd [0x403054], edx, 4
writeCode(0x401c10, [0xc3]); // ret

// ---- root 0x401D00：test eax,eax ; shld [mem], edx, 0（imm-count 0 早退；flags 仍活）----
writeCode(0x401d00, [0x85, 0xc0]); // test eax, eax
writeCode(0x401d02, [0x0f, 0xa4, 0x15, 0x58, 0x30, 0x40, 0x00, 0x00]); // shld [0x403058], edx, 0
writeCode(0x401d0a, [0xc3]); // ret

writeFileSync(out, b);
console.log(
    `wrote ${out} (${FILE_SIZE} B; c2-midblock roots @ 0x401000/0x401100/0x401200/0x401300/0x401400/0x401600/0x401700/0x401800/0x401900/0x401A00/0x401B00/0x401C00/0x401D00, lock probe @ 0x401500)`,
);
