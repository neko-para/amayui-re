#!/usr/bin/env node
// 从 Windows PE 里抽出 RT_GROUP_ICON / RT_ICON 资源，写成一张多尺寸 .ico。
//
// 为什么自己解析 PE：要**可复现**（同一份 exe ⇒ 同一份 .ico 字节），
// 而且不能依赖 GUI 工具 / 第三方包。本脚本只用 node 内置模块：
//   · 读 PE 头 → DataDirectory[2]（资源表）
//   · 走资源目录：Type → Name → Language → IMAGE_RESOURCE_DATA_ENTRY
//   · RT_GROUP_ICON(14) 给出组成员（每个成员的 RT_ICON id + 尺寸 + 字节数）
//   · RT_ICON(3) 给出每个成员的实际像素数据（BMP/DIB，或 Vista+ 的 PNG）
// 输出 ICO 的字节布局严格按 ICONDIR / ICONDIRENTRY，⛔ 不重新编码图像。
//
// 用法：
//   node apps/emulator-lift/tools/win/extract-icon.mjs <exe> --list
//   node apps/emulator-lift/tools/win/extract-icon.mjs <exe> --out <file.ico> [--group <id>]
//
// --list 打表（组 id / 成员 / 尺寸 / 每项字节数 / 是否附带语言版本）；--out 写文件并打同一张表。
// 退出码：0 成功；2 参数错 / 打不开文件；3 没有可用图标资源（含"目录在、数据不在"的加壳 exe）；
//         4 PE 结构不可解析。

import { createHash } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';

const RT_ICON = 3;
const RT_GROUP_ICON = 14;
const RT_VERSION = 16;
const RESOURCE_DIRECTORY_INDEX = 2;
const MAX_RESOURCE_DEPTH = 4;

const USAGE = `usage:
  node apps/emulator-lift/tools/win/extract-icon.mjs <exe> --list
  node apps/emulator-lift/tools/win/extract-icon.mjs <exe> --out <file.ico> [--group <id>]`;

function fail(code, message) {
  process.stderr.write(`extract-icon: ${message}\n`);
  process.exit(code);
}

function parseArgs(argv) {
  const args = { exe: null, list: false, out: null, group: null };
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === '--list') args.list = true;
    else if (a === '--out') args.out = argv[++i] ?? fail(2, '--out needs a path');
    else if (a === '--group') args.group = Number(argv[++i]);
    else if (a === '--help' || a === '-h') {
      process.stdout.write(`${USAGE}\n`);
      process.exit(0);
    } else if (a.startsWith('-')) fail(2, `unknown option ${a}`);
    else if (args.exe === null) args.exe = a;
    else fail(2, `unexpected argument ${a}`);
  }
  if (!args.exe) fail(2, `missing <exe>\n${USAGE}`);
  if (!args.list && !args.out) fail(2, `nothing to do (pass --list and/or --out)\n${USAGE}`);
  if (args.group !== null && !Number.isInteger(args.group)) fail(2, '--group needs an integer resource id');
  return args;
}

// ---- PE 解析 ---------------------------------------------------------------

function parsePe(buf) {
  if (buf.length < 0x40) fail(4, 'file too small to be a PE image');
  if (buf.readUInt16LE(0) !== 0x5a4d) fail(4, 'missing MZ signature');
  const eLfanew = buf.readUInt32LE(0x3c);
  if (eLfanew + 24 > buf.length) fail(4, 'e_lfanew out of range');
  if (buf.readUInt32LE(eLfanew) !== 0x00004550) fail(4, 'missing PE\\0\\0 signature');

  const coff = eLfanew + 4;
  const numberOfSections = buf.readUInt16LE(coff + 2);
  const sizeOfOptionalHeader = buf.readUInt16LE(coff + 16);
  const opt = coff + 20;
  if (opt + sizeOfOptionalHeader > buf.length) fail(4, 'optional header out of range');

  const magic = buf.readUInt16LE(opt);
  // PE32 = 0x10b，PE32+ = 0x20b。两者的 DataDirectory 起点不同。
  const isPe32Plus = magic === 0x20b;
  if (!isPe32Plus && magic !== 0x10b) fail(4, `unknown optional header magic 0x${magic.toString(16)}`);
  const ddOffset = opt + (isPe32Plus ? 112 : 96);
  const ddCountOffset = opt + (isPe32Plus ? 108 : 92);
  const numberOfRvaAndSizes = buf.readUInt32LE(ddCountOffset);
  if (numberOfRvaAndSizes <= RESOURCE_DIRECTORY_INDEX) fail(3, 'PE has no data directory #2 (resources)');
  const resRva = buf.readUInt32LE(ddOffset + RESOURCE_DIRECTORY_INDEX * 8);
  const resSize = buf.readUInt32LE(ddOffset + RESOURCE_DIRECTORY_INDEX * 8 + 4);
  if (resRva === 0 || resSize === 0) fail(3, 'PE has no resource section (DataDirectory[2] is empty)');

  const sectionTable = opt + sizeOfOptionalHeader;
  const sections = [];
  for (let i = 0; i < numberOfSections; i += 1) {
    const s = sectionTable + i * 40;
    if (s + 40 > buf.length) fail(4, 'section table out of range');
    sections.push({
      name: buf.toString('latin1', s, s + 8).replace(/\0+$/, ''),
      virtualSize: buf.readUInt32LE(s + 8),
      virtualAddress: buf.readUInt32LE(s + 12),
      sizeOfRawData: buf.readUInt32LE(s + 16),
      pointerToRawData: buf.readUInt32LE(s + 20),
    });
  }

  const tryRvaToOffset = (rva) => {
    for (const sec of sections) {
      const span = Math.max(sec.virtualSize, sec.sizeOfRawData);
      if (rva >= sec.virtualAddress && rva < sec.virtualAddress + span) {
        const delta = rva - sec.virtualAddress;
        // `.rsrc` 的 VirtualSize 可能远大于 RawDataSize（加壳 exe：目录头在文件里、
        // 像素数据只在运行时展开）⇒ 这里返回 null，由调用方决定"报缺数据"还是继续。
        return delta < sec.sizeOfRawData ? sec.pointerToRawData + delta : null;
      }
    }
    return null;
  };

  const rvaToOffset = (rva) => {
    const off = tryRvaToOffset(rva);
    if (off === null) fail(4, `RVA 0x${rva.toString(16)} is not backed by raw data in any section`);
    return off;
  };

  return { buf, resRva, resSize, rvaToOffset, tryRvaToOffset, sections };
}

// 资源树：Type(目录) → Name(目录) → Language(目录 / 叶子) → IMAGE_RESOURCE_DATA_ENTRY。
// 正常情况下 Language 这层直接是叶子；但链接器 / 打包器可能少一层或多一层，
// ⇒ 递归走完，深度上限防空转，每一片叶子都带上"它在哪一层叫什么"。
function readResources(pe) {
  const leaves = [];
  const topLevel = [];

  const walk = (dirRva, depth, frame) => {
    if (depth > MAX_RESOURCE_DEPTH) fail(4, `resource directory nesting deeper than ${MAX_RESOURCE_DEPTH}`);
    const base = pe.rvaToOffset(dirRva);
    const namedCount = pe.buf.readUInt16LE(base + 12);
    const idCount = pe.buf.readUInt16LE(base + 14);
    const total = namedCount + idCount;
    for (let i = 0; i < total; i += 1) {
      const e = base + 16 + i * 8;
      const nameField = pe.buf.readUInt32LE(e);
      const offsetField = pe.buf.readUInt32LE(e + 4);
      const isNamed = (nameField & 0x80000000) !== 0;
      const isDir = (offsetField & 0x80000000) !== 0;
      const id = isNamed ? null : nameField;
      const label = isNamed ? `<named@0x${(nameField & 0x7fffffff).toString(16)}>` : String(id);
      // ★ OffsetToData **永远相对资源目录基址**（DataDirectory[2] 的 RVA），不是相对当前层。
      const targetRva = pe.resRva + (offsetField & 0x7fffffff);
      if (depth === 0 && id !== null) topLevel.push(id);
      if (isDir) {
        const nextFrame =
          depth === 0
            ? { typeId: id, label, nameId: null }
            : depth === 1
              ? { ...frame, nameId: id, nameLabel: label }
              : { ...frame, langId: id, langLabel: label };
        walk(targetRva, depth + 1, nextFrame);
      } else {
        const dataEntry = pe.tryRvaToOffset(targetRva);
        leaves.push({
          ...frame,
          langId: depth >= 2 ? id : null,
          langLabel: depth >= 2 ? label : null,
          dataRva: dataEntry === null ? null : pe.buf.readUInt32LE(dataEntry),
          size: dataEntry === null ? null : pe.buf.readUInt32LE(dataEntry + 4),
          offset:
            dataEntry === null || pe.buf.readUInt32LE(dataEntry) === 0
              ? null
              : pe.tryRvaToOffset(pe.buf.readUInt32LE(dataEntry)),
        });
      }
    }
  };

  walk(pe.resRva, 0, { typeId: null, label: null, nameId: null });
  return { leaves, topLevel };
}

// ---- RT_GROUP_ICON / RT_ICON ----------------------------------------------

function parseGroupIcon(pe, leaf) {
  const b = pe.buf;
  const off = leaf.offset;
  if (off === null) {
    fail(
      3,
      `RT_GROUP_ICON ${leaf.nameId} data (RVA 0x${(leaf.dataRva ?? 0).toString(16)}, ${leaf.size ?? 0} bytes) ` +
        'is not backed by raw data in this file (packed / protected exe?)',
    );
  }
  const reserved = b.readUInt16LE(off);
  const type = b.readUInt16LE(off + 2);
  const count = b.readUInt16LE(off + 4);
  if (reserved !== 0 || type !== 1) fail(4, `group icon ${leaf.nameId} has bad header (reserved=${reserved}, type=${type})`);
  const members = [];
  for (let i = 0; i < count; i += 1) {
    const e = off + 6 + i * 14;
    if (e + 14 > off + leaf.size) fail(4, `group icon ${leaf.nameId} truncated at member ${i}`);
    members.push({
      width: b.readUInt8(e) === 0 ? 256 : b.readUInt8(e),
      height: b.readUInt8(e + 1) === 0 ? 256 : b.readUInt8(e + 1),
      colorCount: b.readUInt8(e + 2),
      planes: b.readUInt16LE(e + 4),
      bitCount: b.readUInt16LE(e + 6),
      bytesInRes: b.readUInt32LE(e + 8),
      iconId: b.readUInt16LE(e + 12),
    });
  }
  return members;
}

function indexIcons(leaves) {
  // 一个 icon id 可能有多个语言版本。同一 id 取第一个，并记录变体数（--list 打出来）。
  const byId = new Map();
  for (const leaf of leaves.filter((l) => l.typeId === RT_ICON)) {
    if (leaf.nameId === null) continue;
    if (!byId.has(leaf.nameId)) byId.set(leaf.nameId, []);
    byId.get(leaf.nameId).push(leaf);
  }
  return byId;
}

function buildIco(pe, members, iconLeaves) {
  const parts = [];
  for (const m of members) {
    const candidates = iconLeaves.get(m.iconId);
    if (!candidates || candidates.length === 0) fail(3, `RT_ICON id ${m.iconId} referenced by group is missing`);
    const leaf = candidates[0];
    if (leaf.offset === null) {
      fail(
        3,
        `RT_ICON id ${m.iconId} data (RVA 0x${(leaf.dataRva ?? 0).toString(16)}, ${leaf.size ?? 0} bytes) ` +
          'is not backed by raw data in this file (packed / protected exe?)',
      );
    }
    if (leaf.size !== m.bytesInRes) {
      fail(4, `RT_ICON id ${m.iconId}: group says ${m.bytesInRes} bytes, resource is ${leaf.size} bytes`);
    }
    parts.push({ member: m, bytes: pe.buf.subarray(leaf.offset, leaf.offset + leaf.size) });
  }

  const header = Buffer.alloc(6);
  header.writeUInt16LE(0, 0); // reserved
  header.writeUInt16LE(1, 2); // type = icon
  header.writeUInt16LE(parts.length, 4);

  const entries = Buffer.alloc(16 * parts.length);
  let imageOffset = 6 + 16 * parts.length;
  parts.forEach(({ member, bytes }, i) => {
    const e = i * 16;
    entries.writeUInt8(member.width === 256 ? 0 : member.width, e);
    entries.writeUInt8(member.height === 256 ? 0 : member.height, e + 1);
    entries.writeUInt8(member.colorCount, e + 2);
    entries.writeUInt8(0, e + 3); // reserved
    entries.writeUInt16LE(member.planes, e + 4);
    entries.writeUInt16LE(member.bitCount, e + 6);
    entries.writeUInt32LE(bytes.length, e + 8);
    entries.writeUInt32LE(imageOffset, e + 12);
    imageOffset += bytes.length;
  });

  return Buffer.concat([header, entries, ...parts.map((p) => p.bytes)]);
}

// ---- main ------------------------------------------------------------------

const args = parseArgs(process.argv.slice(2));
let buf;
try {
  buf = readFileSync(args.exe);
} catch (err) {
  fail(2, `cannot read ${args.exe}: ${err.message}`);
}

const pe = parsePe(buf);
const { leaves, topLevel } = readResources(pe);
const sha256 = createHash('sha256').update(buf).digest('hex');

const known = new Map([[RT_ICON, 'RT_ICON'], [RT_GROUP_ICON, 'RT_GROUP_ICON'], [RT_VERSION, 'RT_VERSION']]);
const typeNames = [...new Set(topLevel)].sort((a, b) => a - b);

process.stdout.write(`source: ${args.exe}\n`);
process.stdout.write(`sha256: ${sha256}\n`);
process.stdout.write(`size:   ${buf.length} bytes\n`);
process.stdout.write(`resource types: ${typeNames.map((t) => `${known.get(t) ?? `RT_${t}`}(${t})`).join(', ')}\n`);

const groups = leaves.filter((l) => l.typeId === RT_GROUP_ICON && l.nameId !== null);
if (groups.length === 0) fail(3, 'no RT_GROUP_ICON resources (exe carries no icon)');
const iconLeaves = indexIcons(leaves);

const parsed = groups.map((g) => {
  if (g.offset === null) {
    process.stdout.write(
      `group: id=${g.nameId} lang=${g.langId ?? '-'} data=absent ` +
        `(RVA 0x${(g.dataRva ?? 0).toString(16)}, ${g.size ?? 0} bytes not in raw data)\n`,
    );
    return { leaf: g, members: null };
  }
  const members = parseGroupIcon(pe, g);
  const variantCount = (iconLeaves.get(members[0]?.iconId) ?? []).length;
  process.stdout.write(
    `group: id=${g.nameId} lang=${g.langId ?? '-'} members=${members.length} ` +
      `(icon id ${members[0]?.iconId} has ${variantCount} language variant(s))\n`,
  );
  for (const m of members) {
    const variants = iconLeaves.get(m.iconId) ?? [];
    const backed = variants.length > 0 && variants[0].offset !== null;
    process.stdout.write(
      `  ${String(m.width).padStart(3)}x${String(m.height).padEnd(3)} ` +
        `bpp=${String(m.bitCount).padStart(2)} planes=${m.planes} colorCount=${m.colorCount} ` +
        `bytes=${String(m.bytesInRes).padStart(6)} iconId=${m.iconId} langs=${variants.length}` +
        `${backed ? '' : ' data=absent'}\n`,
    );
  }
  return { leaf: g, members };
});

if (args.out) {
  const usable = parsed.filter((g) => g.members !== null);
  if (usable.length === 0) fail(3, `no RT_GROUP_ICON with data backed by raw bytes in ${args.exe}`);
  let chosen;
  if (args.group !== null) {
    chosen = usable.find((g) => g.leaf.nameId === args.group) ?? fail(3, `no usable RT_GROUP_ICON with id ${args.group}`);
  } else {
    // 缺省取成员最多的那一组（并列取 id 最小的）⇒ 同一份 exe 每次选到同一组。
    chosen = usable.slice().sort((a, b) => b.members.length - a.members.length || a.leaf.nameId - b.leaf.nameId)[0];
  }
  const ico = buildIco(pe, chosen.members, iconLeaves);
  writeFileSync(args.out, ico);
  const icoSha = createHash('sha256').update(ico).digest('hex');
  process.stdout.write(`wrote:  ${args.out}\n`);
  process.stdout.write(`ico:    ${ico.length} bytes (group id ${chosen.leaf.nameId}, ${chosen.members.length} images)\n`);
  process.stdout.write(`ico sha256: ${icoSha}\n`);

  // 自校验：把刚写出的 ICO 再按 ICO 格式读一遍，确认每一项的偏移 / 字节数自洽且首尾相接。
  const check = readFileSync(args.out);
  const count = check.readUInt16LE(4);
  if (check.readUInt16LE(0) !== 0 || check.readUInt16LE(2) !== 1) fail(4, 'self-check: bad ICONDIR header');
  if (count !== chosen.members.length) fail(4, `self-check: ICO count ${count} != ${chosen.members.length}`);
  let expectedOffset = 6 + 16 * count;
  for (let i = 0; i < count; i += 1) {
    const e = 6 + i * 16;
    const bytesInRes = check.readUInt32LE(e + 8);
    const imageOffset = check.readUInt32LE(e + 12);
    if (imageOffset !== expectedOffset) fail(4, `self-check: image ${i} starts at ${imageOffset}, expected ${expectedOffset}`);
    if (imageOffset + bytesInRes > check.length) fail(4, `self-check: image ${i} exceeds file end`);
    expectedOffset += bytesInRes;
  }
  if (expectedOffset !== check.length) fail(4, `self-check: trailing bytes (${check.length - expectedOffset})`);
  process.stdout.write(`self-check: ${count} images, contiguous, all inside file\n`);
}
