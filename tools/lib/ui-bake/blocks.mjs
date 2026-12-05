/**
 * tools/lib/ui-bake/blocks.mjs —— **纯工具**：按 alpha 阈值扫 PNG 的连通块（UI 元素边界）
 *
 * 血缘：旧仓 `scripts/uimap/scan_blocks.py`（Python + Pillow）的逐字等价移植。
 * 旧仓用它「先找块，再导出选中 JSON 给清理工作台」；这里保持同一套语义：
 *   · 前景 = `alpha >= 阈值`（默认 128 = 实体范围；要含羽化用 1）；
 *   · **4 邻接** BFS 连通块，按 `(y0, x0)` 排序后编号（从 1 开始）；
 *   · `merge` 只做**矩形合并**（原图连通块只扫一次）：一个维度重叠或间隔 ≤ gap、
 *     另一维度相交 ⇒ 合并成外接矩形并重算前景像素数（`gap=0` 时不合并，与旧仓一致）。
 *
 * ★ 判据只认"块矩形 + 像素数"，**不猜语义**：哪块是按钮、哪块是气泡，由人看坐标/截图判。
 */
import path from 'node:path';

import { readPng } from './image.mjs';

/** alpha 掩码（1 = 前景） */
export function buildMask(bitmap, alphaTh) {
  const { data, width, height } = bitmap;
  const mask = new Uint8Array(width * height);
  for (let i = 0, o = 3; i < mask.length; i += 1, o += 4) mask[i] = data[o] >= alphaTh ? 1 : 0;
  return mask;
}

/**
 * 全图 4 邻接连通块扫描。
 * @param {{data:Buffer,width:number,height:number}} bitmap
 * @returns {{index:number,x0:number,x1:number,y0:number,y1:number,px:number,w:number,h:number}[]}
 */
export function scanAll(bitmap, { alpha = 128, minPx = 300 } = {}) {
  const { width: W, height: H } = bitmap;
  const mask = buildMask(bitmap, alpha);
  const seen = new Uint8Array(W * H);
  const queue = new Int32Array(W * H);
  const comps = [];
  for (let sy = 0; sy < H; sy += 1) {
    for (let sx = 0; sx < W; sx += 1) {
      const start = sy * W + sx;
      if (!mask[start] || seen[start]) continue;
      let head = 0;
      let tail = 0;
      queue[tail++] = start;
      seen[start] = 1;
      let minx = sx;
      let maxx = sx;
      let miny = sy;
      let maxy = sy;
      let n = 0;
      while (head < tail) {
        const idx = queue[head++];
        n += 1;
        const x = idx % W;
        const y = (idx - x) / W;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
        // 4 邻接（与旧仓 nbrs 一致）
        if (x > 0 && mask[idx - 1] && !seen[idx - 1]) { seen[idx - 1] = 1; queue[tail++] = idx - 1; }
        if (x < W - 1 && mask[idx + 1] && !seen[idx + 1]) { seen[idx + 1] = 1; queue[tail++] = idx + 1; }
        if (y > 0 && mask[idx - W] && !seen[idx - W]) { seen[idx - W] = 1; queue[tail++] = idx - W; }
        if (y < H - 1 && mask[idx + W] && !seen[idx + W]) { seen[idx + W] = 1; queue[tail++] = idx + W; }
      }
      if (n >= minPx) comps.push({ x0: minx, x1: maxx, y0: miny, y1: maxy, px: n });
    }
  }
  comps.sort((a, b) => a.y0 - b.y0 || a.x0 - b.x0);
  return comps.map((c, i) => ({ index: i + 1, ...c, w: c.x1 - c.x0 + 1, h: c.y1 - c.y0 + 1 }));
}

/** 矩形内 alpha≥阈值 的前景像素数 */
export function countForeground(bitmap, mask, x0, y0, x1, y1) {
  const { width: W } = bitmap;
  let n = 0;
  for (let y = y0; y <= y1; y += 1) {
    const base = y * W;
    for (let x = x0; x <= x1; x += 1) n += mask[base + x];
  }
  return n;
}

const intervalsOverlapOrNear = (a0, a1, b0, b1, gap) => Math.max(a0, b0) - Math.min(a1, b1) <= gap;
const intervalsIntersect = (a0, a1, b0, b1) => Math.max(a0, b0) <= Math.min(a1, b1);

/** 两个矩形是否可合并（横纵阈值独立，语义见文件头） */
export function rectsMergeable(a, b, gapX, gapY) {
  const xNear = intervalsOverlapOrNear(a.x0, a.x1, b.x0, b.x1, gapX);
  const yNear = intervalsOverlapOrNear(a.y0, a.y1, b.y0, b.y1, gapY);
  const xInt = intervalsIntersect(a.x0, a.x1, b.x0, b.x1);
  const yInt = intervalsIntersect(a.y0, a.y1, b.y0, b.y1);
  return (xNear && yInt) || (yNear && xInt);
}

/**
 * 迭代合并可合并的矩形对（与旧仓 `merge_blocks` 等价：每次合并后继续找，直到稳定）。
 * `gapX`/`gapY` 都为 0 时不合并（旧仓 `main()` 的判断）。
 */
export function mergeBlocks(bitmap, blocks, { alpha = 128, gapX = 0, gapY = 0 } = {}) {
  if ((gapX <= 0 && gapY <= 0) || blocks.length < 2) return blocks;
  const mask = buildMask(bitmap, alpha);
  const work = blocks.map((b) => ({ ...b }));
  let changed = true;
  while (changed) {
    changed = false;
    outer: for (let i = 0; i < work.length; i += 1) {
      for (let j = i + 1; j < work.length; j += 1) {
        const a = work[i];
        const b = work[j];
        if (!rectsMergeable(a, b, gapX, gapY)) continue;
        const x0 = Math.min(a.x0, b.x0);
        const x1 = Math.max(a.x1, b.x1);
        const y0 = Math.min(a.y0, b.y0);
        const y1 = Math.max(a.y1, b.y1);
        work[i] = {
          index: a.index,
          x0, x1, y0, y1,
          px: countForeground(bitmap, mask, x0, y0, x1, y1),
          w: x1 - x0 + 1,
          h: y1 - y0 + 1,
        };
        work.splice(j, 1);
        changed = true;
        break outer;
      }
    }
  }
  work.sort((a, b) => a.y0 - b.y0 || a.x0 - b.x0);
  work.forEach((b, k) => { b.index = k + 1; });
  return work;
}

/** 点落在哪个块的矩形里（按当前顺序取第一个；与旧仓 `blockAt` 同口径） */
export function blockAt(blocks, x, y) {
  for (const b of blocks) if (x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1) return b;
  return null;
}

/**
 * 扫一个 PNG 文件（含合并）。
 * @param {string} file
 * @returns {Promise<{file:string,width:number,height:number,alpha:number,minPx:number,gapX:number,gapY:number,blocks:object[]}>}
 */
export async function scanPngFile(file, { alpha = 128, minPx = 300, gapX = 0, gapY = 0 } = {}) {
  const img = await readPng(file);
  const { width, height } = img.bitmap;
  let blocks = scanAll(img.bitmap, { alpha, minPx });
  blocks = mergeBlocks(img.bitmap, blocks, { alpha, gapX, gapY });
  return { file, width, height, alpha, minPx, gapX, gapY, blocks };
}

/** 旧仓 `scan_blocks.py` 的 JSON 形态（供清理工作台/配方直接吃） */
export function blocksJson(scan) {
  return {
    png: path.basename(scan.file),
    size: { w: scan.width, h: scan.height },
    alpha: scan.alpha,
    min_px: scan.minPx,
    merge_gap_x: scan.gapX,
    merge_gap_y: scan.gapY,
    blocks: scan.blocks,
  };
}
