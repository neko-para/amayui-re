/**
 * tools/lib/zip.mjs — **纯 zip 工具**（无第三方依赖、写入确定性）
 *
 * 写入：deflate + 固定时间戳 + 无 extra 字段 ⇒ **同输入同字节**（可复核、可复现）。
 * 读取：只读中央目录 + `inflateRaw`，任何符合规范的 zip 都能读。
 */
import { deflateRawSync, inflateRawSync } from 'node:zlib';

/** zip 内的固定时间戳（确定性打包） */
const DOS_DATE = ((2026 - 1980) << 9) | (9 << 5) | 30; // 2026-09-30
const DOS_TIME = 0;

const CRC_TABLE = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; n += 1) {
    let c = n;
    for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c;
  }
  return t;
})();

export function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i += 1) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

/**
 * @param {Array<{name:string, data:Buffer, mode?:number}>} entries
 * @param {{unix?:boolean}} [opts] `unix:true` = 按 POSIX 权限位写中央目录（mac `.app` 需要可执行位）。
 *   ⛔ 缺省 `false`：现存调用（`release pack` / win zip）的字节行为**逐字节不变**。
 * @returns {Buffer}
 */
export function buildZip(entries, { unix = false } = {}) {
  const locals = [];
  const centrals = [];
  let offset = 0;
  for (const e of entries) {
    const nameBuf = Buffer.from(e.name, 'utf8');
    const crc = crc32(e.data);
    const comp = deflateRawSync(e.data, { level: 9 });
    const useDeflate = comp.length < e.data.length;
    const payload = useDeflate ? comp : e.data;
    const method = useDeflate ? 8 : 0;

    const local = Buffer.alloc(30 + nameBuf.length);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(0x0800, 6); // UTF-8 文件名
    local.writeUInt16LE(method, 8);
    local.writeUInt16LE(DOS_TIME, 10);
    local.writeUInt16LE(DOS_DATE, 12);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(payload.length, 18);
    local.writeUInt32LE(e.data.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    local.writeUInt16LE(0, 28);
    nameBuf.copy(local, 30);
    locals.push(local, payload);

    const central = Buffer.alloc(46 + nameBuf.length);
    central.writeUInt32LE(0x02014b50, 0);
    // version made by：低字节 = zip 版本，高字节 = 宿主 OS。3 = Unix，0 = FAT。
    //   ★ 只有 mac 包传 unix:true；其余保持 20（FAT），现有 zip 的字节完全不变。
    central.writeUInt16LE(unix ? 0x031e : 20, 4);
    central.writeUInt16LE(20, 6);
    central.writeUInt16LE(0x0800, 8);
    central.writeUInt16LE(method, 10);
    central.writeUInt16LE(DOS_TIME, 12);
    central.writeUInt16LE(DOS_DATE, 14);
    central.writeUInt32LE(crc, 16);
    central.writeUInt32LE(payload.length, 20);
    central.writeUInt32LE(e.data.length, 24);
    central.writeUInt16LE(nameBuf.length, 28);
    central.writeUInt16LE(0, 30);
    central.writeUInt16LE(0, 32);
    central.writeUInt16LE(0, 34);
    central.writeUInt16LE(0, 36);
    // external attributes：高 16 位是 POSIX st_mode（含文件类型位 0o100000），低 16 位是 DOS 属性。
    //   ★ 模式必须来自调用方的**固定表**，不许用 `fs.stat().mode`（umask / 平台会让字节漂）。
    const mode = unix ? ((e.mode ?? 0o644) | 0o100000) : 0o644;
    central.writeUInt32LE((mode << 16) >>> 0, 38);
    central.writeUInt32LE(offset, 42);
    nameBuf.copy(central, 46);
    centrals.push(central);

    offset += local.length + payload.length;
  }
  const centralBuf = Buffer.concat(centrals);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(0, 4);
  eocd.writeUInt16LE(0, 6);
  eocd.writeUInt16LE(entries.length, 8);
  eocd.writeUInt16LE(entries.length, 10);
  eocd.writeUInt32LE(centralBuf.length, 12);
  eocd.writeUInt32LE(offset, 16);
  eocd.writeUInt16LE(0, 20);
  return Buffer.concat([...locals, centralBuf, eocd]);
}

/**
 * 读中央目录，**保留权限位**（`readZip` 只给名字 → 内容；守卫要断言执行位就需要这一份）。
 *
 * `mode` 是 POSIX 权限位（已剥掉文件类型位，例如 `0o755`）；`fileType` 是 `0o100000`（普通文件）。
 * 非 Unix 宿主写出来的 zip（`version made by` 高字节 = 0）`mode` 也按中央目录里写的那样报出来
 * （缺省 0o644），调用方自己决定要不要信它。
 *
 * @returns {Array<{name:string, data:Buffer, method:number, crc:number,
 *   compressedSize:number, size:number, versionMadeBy:number, madeByOs:number,
 *   externalAttrs:number, mode:number, fileType:number}>}
 */
export function readZipEntries(buf) {
  let eocd = -1;
  const min = Math.max(0, buf.length - 22 - 0xffff);
  for (let i = buf.length - 22; i >= min; i -= 1) {
    if (buf.readUInt32LE(i) === 0x06054b50) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0) throw new Error('不是有效的 zip：找不到 EOCD');
  const count = buf.readUInt16LE(eocd + 10);
  let off = buf.readUInt32LE(eocd + 16);
  const out = [];
  for (let n = 0; n < count; n += 1) {
    if (buf.readUInt32LE(off) !== 0x02014b50) throw new Error('zip 中央目录损坏');
    const versionMadeBy = buf.readUInt16LE(off + 4);
    const method = buf.readUInt16LE(off + 10);
    const crc = buf.readUInt32LE(off + 16);
    const compSize = buf.readUInt32LE(off + 20);
    const size = buf.readUInt32LE(off + 24);
    const nameLen = buf.readUInt16LE(off + 28);
    const extraLen = buf.readUInt16LE(off + 30);
    const commentLen = buf.readUInt16LE(off + 32);
    const externalAttrs = buf.readUInt32LE(off + 38);
    const localOff = buf.readUInt32LE(off + 42);
    const name = buf.subarray(off + 46, off + 46 + nameLen).toString('utf8');
    const lNameLen = buf.readUInt16LE(localOff + 26);
    const lExtraLen = buf.readUInt16LE(localOff + 28);
    const dataStart = localOff + 30 + lNameLen + lExtraLen;
    const raw = buf.subarray(dataStart, dataStart + compSize);
    const stMode = externalAttrs >>> 16;
    out.push({
      name,
      data: method === 8 ? inflateRawSync(raw) : Buffer.from(raw),
      method,
      crc,
      compressedSize: compSize,
      size,
      versionMadeBy,
      madeByOs: versionMadeBy >>> 8,
      externalAttrs,
      mode: stMode & 0o7777,
      fileType: stMode & 0o170000,
    });
    off += 46 + nameLen + extraLen + commentLen;
  }
  return out;
}

/** @returns {Map<string, Buffer>} 文件名 → 内容 */
export function readZip(buf) {
  const out = new Map();
  for (const e of readZipEntries(buf)) out.set(e.name, e.data);
  return out;
}
