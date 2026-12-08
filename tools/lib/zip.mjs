/**
 * tools/lib/zip.mjs — **确定性 zip 的薄封装**（读 / 写都由 `adm-zip` 完成）
 *
 * ★ 为什么不再自己写中央目录：zip 的 local header / central directory / external attrs /
 *   ZIP64 / data descriptor 都是规范细节，自己拼一遍只会多一份**脆弱**的实现。这里只保留
 *   本仓真正需要的那一条纪律：**同输入 ⇒ 同字节**（固定 DOS 时间、固定 version-made-by、
 *   固定 external attrs、固定条目顺序），其余交给 `adm-zip`。
 * ★ `unix:true` 只给 mac `.app` 用：主可执行必须 0755（否则解压后双击无效）；缺省仍是
 *   FAT / 0644，保持 `release pack` 等现有调用的 zip 行为不变（**字节会变**：库的压缩实现与
 *   旧手写实现不同，但"同输入同字节"与"条目/模式正确"这两条判据不变）。
 */
import { crc32 as zlibCrc32 } from 'node:zlib';

import AdmZip from 'adm-zip';

/** zip 内的固定时间戳（确定性打包；DOS 时间没有时区，按本地 2026-09-30 00:00 写） */
const FIXED_MTIME = new Date(2026, 8, 30, 0, 0, 0);

/** 缺省文件模式（FAT 包）；`unix:true` 时主可执行用 0755 */
const FILE_MODE = 0o644;

/** CRC-32（PNG chunk 等调用方用；Node 22+ 的 `zlib.crc32`） */
export function crc32(buf, value = 0) {
  return zlibCrc32(buf, value) >>> 0;
}

/**
 * 写一个确定性 zip。
 *
 * @param {Array<{name:string, data:Buffer|Uint8Array, mode?:number}>} entries
 *   条目顺序 = 数组顺序（调用方负责排序；⛔ 不要依赖对象键序）。
 * @param {{unix?:boolean}} [opts] `unix:true` = 用 Unix 宿主的 external attrs（mac `.app`）；
 *   缺省 `false` = FAT / 0644（与既有 win zip / 补丁包同一档）。
 * @returns {Buffer}
 */
export function buildZip(entries, { unix = false } = {}) {
  const zip = new AdmZip();
  for (const e of entries) {
    if (!e || typeof e.name !== 'string' || e.name.length === 0) {
      throw new Error('buildZip：条目缺少非空 name');
    }
    const data = Buffer.isBuffer(e.data) ? e.data : Buffer.from(e.data ?? []);
    const mode = unix ? (e.mode ?? FILE_MODE) : FILE_MODE;
    const entry = zip.addFile(e.name, data, '', mode);
    // ★ 固定时间 / 宿主 OS / external attrs（`adm-zip` 的缺省会取当前时间与当前宿主 OS）。
    entry.header.time = FIXED_MTIME;
    entry.header.made = unix ? 0x031e : 20; // 高字节 = OS（3 = Unix / 0 = FAT），低字节 = zip 2.0
    entry.attr = unix ? (((((mode | 0o100000) << 16) >>> 0))) : (FILE_MODE << 16);
  }
  return zip.toBuffer();
}

/**
 * 读中央目录，**保留权限位**（`readZip` 只给名字 → 内容；守卫要断言执行位就需要这一份）。
 *
 * @param {Buffer|Uint8Array} buf
 * @returns {Array<{name:string, data:Buffer, method:number, crc:number,
 *   compressedSize:number, size:number, versionMadeBy:number, madeByOs:number,
 *   externalAttrs:number, mode:number, fileType:number}>}
 */
export function readZipEntries(buf) {
  const zip = new AdmZip(Buffer.isBuffer(buf) ? buf : Buffer.from(buf));
  const out = [];
  for (const e of zip.getEntries()) {
    if (e.isDirectory) continue;
    const externalAttrs = e.attr >>> 0;
    const stMode = externalAttrs >>> 16;
    out.push({
      name: e.entryName.replace(/\\/g, '/'),
      data: e.getData(),
      method: e.header.method,
      crc: e.header.crc >>> 0,
      compressedSize: e.header.compressedSize,
      size: e.header.size,
      versionMadeBy: e.header.made,
      madeByOs: e.header.made >>> 8,
      externalAttrs,
      mode: stMode & 0o7777,
      fileType: stMode & 0o170000,
    });
  }
  return out;
}

/** @returns {Map<string, Buffer>} 文件名 → 内容 */
export function readZip(buf) {
  const out = new Map();
  for (const e of readZipEntries(buf)) out.set(e.name, e.data);
  return out;
}
