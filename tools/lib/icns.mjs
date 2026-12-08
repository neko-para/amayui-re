/**
 * tools/lib/icns.mjs — **纯 node 的 `.ico` → `.icns`**（无第三方依赖、确定性）
 *
 * 为什么不是"读 `.ico` 的 PNG 块"：仓库里 `apps/emulator-lift/assets/win/amayui.ico`
 * 实测 **15 个条目全是 DIB/BMP、0 个 PNG**，最大只有 256×256（见 `tools/package.md`）。
 * 所以这里走：解 256 的 DIB（BGRA、自下而上）→ 编码 PNG → 下采样 128/64/32 → 写 `icns`。
 *
 * ★ **只写有真源的尺寸**：`ic08`256 · `ic13`256 · `ic07`128 · `ic12`64 · `ic11`32。
 *   ⛔ 不把 256 放大到 512/1024 冒充 Retina 大图；将来拿到 1024 源图再在这里加类型即可。
 * ★ 同输入 ⇒ 同字节：PNG 用固定过滤（每行 filter 0）+ deflate level 9，icns 条目顺序固定。
 */
import { deflateSync } from 'node:zlib';

import { crc32 } from './zip.mjs';

const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

/** ICO 条目里"宽/高 = 0"表示 256（一个字节放不下 256） */
const icoDim = (b) => (b === 0 ? 256 : b);

/** PNG chunk：长度 + 类型 + 数据 + CRC */
function chunk(type, data) {
  const typeBuf = Buffer.from(type, 'latin1');
  const out = Buffer.alloc(12 + data.length);
  out.writeUInt32BE(data.length, 0);
  typeBuf.copy(out, 4);
  data.copy(out, 8);
  out.writeUInt32BE(crc32(Buffer.concat([typeBuf, data])), 8 + data.length);
  return out;
}

/**
 * RGBA（8 bit/通道，逐行自上而下）→ PNG。
 * @param {Buffer} rgba
 * @param {number} width
 * @param {number} height
 * @returns {Buffer}
 */
export function encodePng(rgba, width, height) {
  if (rgba.length !== width * height * 4) throw new Error(`RGBA 长度不对：${rgba.length} ≠ ${width}×${height}×4`);
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 6; // color type = RGBA
  ihdr[10] = 0; // compression
  ihdr[11] = 0; // filter
  ihdr[12] = 0; // interlace
  const raw = Buffer.alloc((width * 4 + 1) * height);
  for (let y = 0; y < height; y += 1) {
    const at = y * (width * 4 + 1);
    raw[at] = 0; // filter: None（确定性）
    rgba.copy(raw, at + 1, y * width * 4, (y + 1) * width * 4);
  }
  return Buffer.concat([
    PNG_SIGNATURE,
    chunk('IHDR', ihdr),
    chunk('IDAT', deflateSync(raw, { level: 9 })),
    chunk('IEND', Buffer.alloc(0)),
  ]);
}

/**
 * 面积平均下采样（只做缩小；同输入同字节）。
 * 对 alpha 直接平均（本仓图标是**不透明方图**，alpha 全 255；将来有透明边时可再改成预乘）。
 */
export function resizeRgba(src, sw, sh, dw, dh) {
  if (sw === dw && sh === dh) return Buffer.from(src);
  const out = Buffer.alloc(dw * dh * 4);
  for (let y = 0; y < dh; y += 1) {
    const sy0 = Math.floor((y * sh) / dh);
    const sy1 = Math.max(sy0 + 1, Math.floor(((y + 1) * sh) / dh));
    for (let x = 0; x < dw; x += 1) {
      const sx0 = Math.floor((x * sw) / dw);
      const sx1 = Math.max(sx0 + 1, Math.floor(((x + 1) * sw) / dw));
      let r = 0;
      let g = 0;
      let b = 0;
      let a = 0;
      let n = 0;
      for (let sy = sy0; sy < sy1; sy += 1) {
        for (let sx = sx0; sx < sx1; sx += 1) {
          const i = (sy * sw + sx) * 4;
          r += src[i];
          g += src[i + 1];
          b += src[i + 2];
          a += src[i + 3];
          n += 1;
        }
      }
      const o = (y * dw + x) * 4;
      out[o] = Math.round(r / n);
      out[o + 1] = Math.round(g / n);
      out[o + 2] = Math.round(b / n);
      out[o + 3] = Math.round(a / n);
    }
  }
  return out;
}

/**
 * 解 ICO 的一个 DIB 条目（只支持 24/32bpp BI_RGB；本仓的源图标正是 32bpp）。
 * @returns {{width:number, height:number, rgba:Buffer, problems:string[]}}
 */
function decodeDib(entry, data) {
  const problems = [];
  if (data.length < 40) return { problems: ['DIB 头不足 40 字节'] };
  const biSize = data.readUInt32LE(0);
  const biWidth = data.readInt32LE(4);
  const biHeight = data.readInt32LE(8);
  const bitCount = data.readUInt16LE(14);
  const compression = data.readUInt32LE(16);
  if (biSize < 40) problems.push(`BITMAPINFOHEADER 只有 ${biSize} 字节`);
  if (compression !== 0) problems.push(`DIB 用了压缩 ${compression}（只支持 BI_RGB）`);
  if (![24, 32].includes(bitCount)) problems.push(`DIB 是 ${bitCount}bpp（只支持 24/32）`);
  if (biWidth !== entry.width) problems.push(`DIB 宽度 ${biWidth} ≠ 条目 ${entry.width}`);
  const actualHeight = Math.abs(biHeight) === entry.height * 2 ? entry.height : Math.abs(biHeight);
  if (actualHeight !== entry.height) problems.push(`DIB 高度 ${biHeight} 与条目 ${entry.height} 对不上`);
  if (problems.length) return { problems };

  const stride = Math.floor((entry.width * bitCount + 31) / 32) * 4;
  const pixelOffset = biSize + (bitCount <= 8 ? (1 << bitCount) * 4 : 0);
  const needed = pixelOffset + stride * entry.height;
  if (data.length < needed) {
    return { problems: [`DIB 像素数据不足：${data.length} < ${needed}`] };
  }
  const rgba = Buffer.alloc(entry.width * entry.height * 4);
  const bottomUp = biHeight > 0;
  for (let y = 0; y < entry.height; y += 1) {
    const srcRow = bottomUp ? entry.height - 1 - y : y;
    for (let x = 0; x < entry.width; x += 1) {
      const s = pixelOffset + srcRow * stride + x * (bitCount / 8);
      const o = (y * entry.width + x) * 4;
      rgba[o] = data[s + 2];
      rgba[o + 1] = data[s + 1];
      rgba[o + 2] = data[s];
      rgba[o + 3] = bitCount === 32 ? data[s + 3] : 255;
    }
  }
  return { width: entry.width, height: entry.height, rgba, problems: [] };
}

/**
 * 读 `.ico` 目录（不依赖任何图像库）。
 * @returns {{entries:Array<{width:number,height:number,bitCount:number,bytes:number,offset:number,kind:'dib'|'png',data:Buffer}>, problems:string[]}}
 */
export function parseIco(buf) {
  const problems = [];
  if (buf.length < 6) return { entries: [], problems: ['不是 .ico：不足 6 字节'] };
  if (buf.readUInt16LE(0) !== 0 || buf.readUInt16LE(2) !== 1) {
    return { entries: [], problems: ['不是 .ico：reserved / type 不对（期望 0 / 1）'] };
  }
  const count = buf.readUInt16LE(4);
  if (!count) problems.push('.ico 里没有任何条目');
  if (buf.length < 6 + count * 16) return { entries: [], problems: [...problems, '.ico 目录被截断'] };
  const entries = [];
  for (let i = 0; i < count; i += 1) {
    const at = 6 + i * 16;
    const width = icoDim(buf[at]);
    const height = icoDim(buf[at + 1]);
    const bitCount = buf.readUInt16LE(at + 6);
    const bytes = buf.readUInt32LE(at + 8);
    const offset = buf.readUInt32LE(at + 12);
    if (offset + bytes > buf.length) {
      problems.push(`第 ${i} 个条目越界（offset ${offset} + ${bytes} > ${buf.length}）`);
      continue;
    }
    const data = buf.subarray(offset, offset + bytes);
    const kind = data.subarray(0, 8).equals(PNG_SIGNATURE) ? 'png' : 'dib';
    entries.push({ width, height, bitCount, bytes, offset, kind, data });
  }
  return { entries, problems };
}

/**
 * `.ico` → `.icns`（只写有真源的尺寸：256 原生 + 128/64/32 下采样）。
 * @returns {{buf:Buffer|null, types:string[], width:number, height:number, problems:string[]}}
 */
export function buildIcns(icoBuf) {
  const { entries, problems } = parseIco(icoBuf);
  if (problems.length) return { buf: null, types: [], width: 0, height: 0, problems };
  // 选最大的 24/32bpp DIB；本仓只有 256 那一项满足"原生 256"。
  const candidates = entries
    .filter((e) => e.kind === 'dib' && [24, 32].includes(e.bitCount))
    .sort((a, b) => b.width * b.height - a.width * a.height || a.offset - b.offset);
  if (!candidates.length) {
    return { buf: null, types: [], width: 0, height: 0, problems: ['.ico 里没有可解的 24/32bpp DIB（有 PNG 载荷时请换成真源图）'] };
  }
  const best = candidates[0];
  if (best.width < 256 || best.height < 256) {
    return {
      buf: null,
      types: [],
      width: best.width,
      height: best.height,
      problems: [`最大 DIB 只有 ${best.width}×${best.height}；`.concat('mac 图标需要 256 源（不放大冒充 512/1024）')],
    };
  }
  const decoded = decodeDib(best, best.data);
  if (decoded.problems.length) return { buf: null, types: [], width: best.width, height: best.height, problems: decoded.problems };
  const rgba = decoded.width === 256 && decoded.height === 256 ? decoded.rgba : resizeRgba(decoded.rgba, decoded.width, decoded.height, 256, 256);
  const png256 = encodePng(rgba, 256, 256);

  const wanted = [
    ['ic08', 256, png256],
    ['ic13', 256, png256],
    ['ic07', 128, encodePng(resizeRgba(rgba, 256, 256, 128, 128), 128, 128)],
    ['ic12', 64, encodePng(resizeRgba(rgba, 256, 256, 64, 64), 64, 64)],
    ['ic11', 32, encodePng(resizeRgba(rgba, 256, 256, 32, 32), 32, 32)],
  ];
  const parts = [];
  for (const [type, , png] of wanted) {
    const head = Buffer.alloc(8);
    head.write(type, 0, 'latin1');
    head.writeUInt32BE(8 + png.length, 4);
    parts.push(head, png);
  }
  const body = Buffer.concat(parts);
  const head = Buffer.alloc(8);
  head.write('icns', 0, 'latin1');
  head.writeUInt32BE(8 + body.length, 4);
  return { buf: Buffer.concat([head, body]), types: wanted.map(([t]) => t), width: 256, height: 256, problems: [] };
}

/**
 * 读 `.icns` 目录（守卫用：断言类型集合 / 不是把 `.ico` 改名）。
 * @returns {{magic:string, types:Array<{type:string, length:number}>, problems:string[]}}
 */
export function readIcns(buf) {
  const problems = [];
  if (buf.length < 8) return { magic: '', types: [], problems: ['不足 8 字节'] };
  const magic = buf.subarray(0, 4).toString('latin1');
  if (magic !== 'icns') problems.push(`magic 不是 icns（是 ${JSON.stringify(magic)}）`);
  const total = buf.readUInt32BE(4);
  if (total !== buf.length) problems.push(`头里的总长 ${total} ≠ 实际 ${buf.length}`);
  const types = [];
  let off = 8;
  while (off + 8 <= buf.length) {
    const type = buf.subarray(off, off + 4).toString('latin1');
    const length = buf.readUInt32BE(off + 4);
    if (length < 8 || off + length > buf.length) {
      problems.push(`条目 ${type} 长度 ${length} 越界`);
      break;
    }
    types.push({ type, length });
    off += length;
  }
  if (off !== buf.length) problems.push(`条目总长 ${off} ≠ ${buf.length}`);
  return { magic, types, problems };
}
