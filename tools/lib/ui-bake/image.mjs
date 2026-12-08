/**
 * tools/lib/ui-bake/image.mjs —— **领域模型**：UI 烘焙用的图像表示与像素算子
 *
 * 判据口径：**像素级相同**（不看 PNG 字节）。所以这里只做两件必须精确的事：
 *   ① 像素算子（列/行填充、整块复制、恢复、`src over` 合成）；② PNG 编解码。
 *
 * ★ 为什么 `src over` 要自己写、不用 Jimp 自带的 `composite`/`blit`：
 *   Jimp 的 `blit` 用的是 `（a*(s-d) - d + 255) >> 8 + d` 与 `alpha = dstA + srcA`，
 *   那是**另一种混合口径**；旧仓产物是 `PIL.Image.alpha_composite` 出来的，
 *   实测两者在边缘反锯齿像素上差 1（SO002 一个块就 1109 个像素差）。
 *   下面这份是 PIL `alpha_composite` 的等价整数实现（最终通道四舍五入）。
 */
import fs from 'node:fs';
import { Jimp } from 'jimp';

export const TRANSPARENT = { r: 0, g: 0, b: 0, a: 0 };

/** 创建一个空白 RGBA 图层（用于先渲文字、再合成） */
export function blank(width, height) {
  return Jimp.fromBitmap({ data: Buffer.alloc(width * height * 4), width, height });
}

/** 从 AGF 解出的原始 RGBA 建图 */
export function fromRgba(rgba, width, height) {
  return Jimp.fromBitmap({ data: Buffer.from(rgba), width, height });
}

/** 读 PNG 文件（Jimp 编解码经实测无损：编码→回读逐通道相同） */
export async function readPng(file) {
  return Jimp.read(file);
}

/** 写 PNG 文件 */
export async function writePng(img, file) {
  fs.writeFileSync(file, await img.getBuffer('image/png'));
  return file;
}

export const clone = (img) => img.clone();
export const size = (img) => ({ w: img.bitmap.width, h: img.bitmap.height });

/** 逐通道比较：返回 `{ channels, maxDelta, bbox }`（bbox 用像素坐标，null 表示完全相同） */
export function diff(a, b) {
  const A = a.bitmap;
  const B = b.bitmap;
  if (A.width !== B.width || A.height !== B.height) {
    return { channels: -1, maxDelta: -1, bbox: null, sizeMismatch: true };
  }
  let channels = 0;
  let maxDelta = 0;
  let x0 = Infinity;
  let y0 = Infinity;
  let x1 = -Infinity;
  let y1 = -Infinity;
  for (let y = 0; y < A.height; y += 1) {
    for (let x = 0; x < A.width; x += 1) {
      const o = (y * A.width + x) * 4;
      let hit = false;
      for (let k = 0; k < 4; k += 1) {
        const d = Math.abs(A.data[o + k] - B.data[o + k]);
        if (d !== 0) {
          hit = true;
          channels += 1;
          if (d > maxDelta) maxDelta = d;
        }
      }
      if (hit) {
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x + 1 > x1) x1 = x + 1;
        if (y + 1 > y1) y1 = y + 1;
      }
    }
  }
  return { channels, maxDelta, bbox: channels ? [x0, y0, x1, y1] : null };
}

// ─────────────────────────────────────────────────────────── 像素算子

/** 一个块矩形（`x1`/`y1` 含端，与旧仓导出的 JSON 同口径） */
const clampRegion = (img, r) => {
  const { width: w, height: h } = img.bitmap;
  return {
    x0: Math.max(0, r.x0),
    y0: Math.max(0, r.y0),
    x1: Math.min(w - 1, r.x1),
    y1: Math.min(h - 1, r.y1),
  };
};

/**
 * 列填充（旧仓 `clean_fill.py` 的语义，**半开区间**，别改成闭区间）：
 *   · 保留左 `keepL` px、右 `keepR` px、上 `keepT` px、下 `keepB` px；
 *   · 被填的 x 范围是 `[x0+keepL, x1-keepR+1)` —— 注意右端是 **x1-keepR+1 取不到**，
 *     等价于"保留带从 x1-keepR+1 开始"，与旧仓 Python 的 `range(x0+keep_l, x1-keep_r+1)` 逐字对应；
 *   · 中间**每一行复制 `fillCol` 那一列**的像素（纯色底/渐变底都适用：逐行复制保留每行渐变值）。
 *
 * ★ 这里必须与旧仓逐字对齐：闭区间会多吃/少吃一列，SO002 上就是 2572 个像素的偏差。
 */
export function fillColumns(img, r, keepL, keepR, keepT = 0, keepB = 0) {
  const { width: w, data } = img.bitmap;
  const { x0, y0, x1, y1 } = clampRegion(img, r);
  for (let y = y0 + keepT; y < y1 - keepB + 1; y += 1) {
    const so = (y * w + r.fillCol) * 4;
    const p = [data[so], data[so + 1], data[so + 2], data[so + 3]];
    for (let x = x0 + keepL; x < x1 - keepR + 1; x += 1) {
      const o = (y * w + x) * 4;
      data[o] = p[0];
      data[o + 1] = p[1];
      data[o + 2] = p[2];
      data[o + 3] = p[3];
    }
  }
  return img;
}

/**
 * 行填充（列填充的并列模式，同样**半开区间**）：区域中间**每列复制 `fillRow` 那一行**的像素；
 * 保留带口径同 {@link fillColumns}（适合背景横向一致的场合）。
 */
export function fillRows(img, r, keepL, keepR, keepT = 0, keepB = 0) {
  const { width: w, data } = img.bitmap;
  const { x0, y0, x1, y1 } = clampRegion(img, r);
  for (let x = x0 + keepL; x < x1 - keepR + 1; x += 1) {
    const so = (r.fillRow * w + x) * 4;
    const p = [data[so], data[so + 1], data[so + 2], data[so + 3]];
    for (let y = y0 + keepT; y < y1 - keepB + 1; y += 1) {
      const o = (y * w + x) * 4;
      data[o] = p[0];
      data[o + 1] = p[1];
      data[o + 2] = p[2];
      data[o + 3] = p[3];
    }
  }
  return img;
}

/** 置透明（旧仓 `clean_fill.py --transparent`） */
export function makeTransparent(img, r) {
  const { width: w, data } = img.bitmap;
  const { x0, y0, x1, y1 } = clampRegion(img, r);
  for (let y = y0; y <= y1; y += 1) {
    for (let x = x0; x <= x1; x += 1) data[(y * w + x) * 4 + 3] = 0;
  }
  return img;
}

/**
 * 椭圆内填纯色（`flat` 清理算子）。
 *
 * 用途：抹掉气泡/圆章里的一整块字，并把内部恢复成平色。
 * 判据是**像素中心**落在椭圆内：`((x+0.5-cx)/rx)² + ((y+0.5-cy)/ry)² <= 1`。
 * 椭圆由配方给（按环内边界拟合），所以**边缘（黑环）不动** —— 这与 `fill` 的
 * "复制某一列/行"不同：气泡内没有一列/一行是全程干净的，列/行填充会留下条纹。
 *
 * @param {object} img Jimp 图
 * @param {{cx:number,cy:number,rx:number,ry:number}} ellipse
 * @param {[number,number,number,number]} color RGBA
 */
export function fillEllipse(img, { cx, cy, rx, ry }, color) {
  const { width: w, height: h, data } = img.bitmap;
  const [r, g, b, a] = color;
  const y0 = Math.max(0, Math.floor(cy - ry));
  const y1 = Math.min(h - 1, Math.ceil(cy + ry));
  for (let y = y0; y <= y1; y += 1) {
    const dy = (y + 0.5 - cy) / ry;
    if (Math.abs(dy) > 1) continue;
    const half = rx * Math.sqrt(1 - dy * dy);
    const xa = Math.max(0, Math.ceil(cx - half - 0.5));
    const xb = Math.min(w - 1, Math.floor(cx + half - 0.5));
    for (let x = xa; x <= xb; x += 1) {
      const o = (y * w + x) * 4;
      data[o] = r;
      data[o + 1] = g;
      data[o + 2] = b;
      data[o + 3] = a;
    }
  }
  return img;
}

/**
 * 擦字平填（`eraseText` 清理算子）：把一块区域里的**文字（白描边 + 被它围住的字芯 + 1px 抗锯齿）**
 * 全部填成纯色，**环/边框一个像素不动**。
 *
 * 为什么不用椭圆平填：气泡里文字的白边离黑环最近只有 ~0.7px（SO027 实测），椭圆要盖住白边
 * 就必然吃掉黑环；而"从区域边界泛洪"能精确找出**被白边围住**的部分 —— 黑环是深色、且在
 * 白边外面，会被泛洪标记为 outside，不会进 mask。
 *
 * 算法：
 *   ① 白掩码 = `alpha>=250 && min(r,g,b) >= whiteMin`；
 *   ② 从区域四边泛洪 **非白** 像素 → outside；`text = 白 ∪ (非白 且 非 outside)`（=白边 + 字芯）；
 *   ③ 按 `grow` px（切比雪夫）膨胀，吃掉抗锯齿边；
 *   ④ 填 `color`。
 */
export function eraseText(img, box, color, { whiteMin = 210, grow = 1, fillDistance = 64 } = {}) {
  const { width: w, height: h, data } = img.bitmap;
  const { x0, y0, x1, y1 } = clampRegion(img, box);
  const rw = x1 - x0 + 1;
  const rh = y1 - y0 + 1;
  const white = new Uint8Array(rw * rh);
  for (let j = 0; j < rh; j += 1) {
    for (let i = 0; i < rw; i += 1) {
      const o = ((y0 + j) * w + (x0 + i)) * 4;
      white[j * rw + i] = data[o + 3] >= 250 && Math.min(data[o], data[o + 1], data[o + 2]) >= whiteMin ? 1 : 0;
    }
  }
  const outside = new Uint8Array(rw * rh);
  const queue = new Int32Array(rw * rh);
  let head = 0;
  let tail = 0;
  const seed = (j, i) => {
    const k = j * rw + i;
    if (!white[k] && !outside[k]) {
      outside[k] = 1;
      queue[tail++] = k;
    }
  };
  for (let i = 0; i < rw; i += 1) {
    seed(0, i);
    seed(rh - 1, i);
  }
  for (let j = 0; j < rh; j += 1) {
    seed(j, 0);
    seed(j, rw - 1);
  }
  while (head < tail) {
    const k = queue[head++];
    const j = Math.floor(k / rw);
    const i = k - j * rw;
    if (i > 0) seed(j, i - 1);
    if (i < rw - 1) seed(j, i + 1);
    if (j > 0) seed(j - 1, i);
    if (j < rh - 1) seed(j + 1, i);
  }
  const [r, g, b, a] = color;
  const g0 = Math.max(0, grow);
  // ★ 膨胀必须**只从原始文字 mask 扩一圈**：如果在同一个循环里边写 fillMask 边遍历，
  //   新写入的像素会在后续迭代里继续当种子（级联膨胀），一路把整块气泡里所有非深色像素
  //   都填成背景色 —— SO027 实测会把黑环的浅色抗锯齿涂成粉色，看起来像"背景盖住黑边"。
  //   ★ 膨胀只补**离填充色足够近**的像素（`fillDistance`）：旧字最外圈 AA 是白→粉的混合色，
  //   离 #F09EC1 只有几十；黑环/横幅的深色 AA 离得很远（>100）⇒ 保住环。单纯用"深色阈值"
  //   会漏掉环的浅色 AA（SO027 的 (159,70,76)/(172,108,126) max=159/172 > 140）。
  const fillMask = new Uint8Array(rw * rh);
  for (let j = 0; j < rh; j += 1) {
    for (let i = 0; i < rw; i += 1) {
      const k = j * rw + i;
      if (white[k] || !outside[k]) fillMask[k] = 1;
    }
  }
  const halo = new Uint8Array(rw * rh);
  for (let j = 0; j < rh; j += 1) {
    for (let i = 0; i < rw; i += 1) {
      if (!fillMask[j * rw + i]) continue;
      for (let dj = -g0; dj <= g0; dj += 1) {
        const nj = j + dj;
        if (nj < 0 || nj >= rh) continue;
        for (let di = -g0; di <= g0; di += 1) {
          const ni = i + di;
          if (ni < 0 || ni >= rw) continue;
          const nk = nj * rw + ni;
          if (fillMask[nk] || halo[nk]) continue;
          const o = ((y0 + nj) * w + (x0 + ni)) * 4;
          if (data[o + 3] < 128) continue;
          const dr = data[o] - r;
          const dg = data[o + 1] - g;
          const db = data[o + 2] - b;
          if (Math.sqrt(dr * dr + dg * dg + db * db) <= fillDistance) halo[nk] = 1;
        }
      }
    }
  }
  for (let k = 0; k < fillMask.length; k += 1) if (halo[k]) fillMask[k] = 1;
  for (let j = 0; j < rh; j += 1) {
    for (let i = 0; i < rw; i += 1) {
      if (!fillMask[j * rw + i]) continue;
      const o = ((y0 + j) * w + (x0 + i)) * 4;
      data[o] = r;
      data[o + 1] = g;
      data[o + 2] = b;
      data[o + 3] = a;
    }
  }
  return img;
}

/**
 * 人工像素修补（`pixels` 清理算子）：把指定坐标的像素设成指定颜色。
 * 用于 1–2px 的补色/去点（例如环内缘被旧字压住的一格 AA）——这类"该不该补"是**人工裁决**，
 * 不适合再用泛洪/颜色距离去猜；把坐标和颜色写进 recipe 就是可审计的。
 */
export function setPixels(img, at) {
  const { width: w, height: h, data } = img.bitmap;
  for (const p of at) {
    if (p.x < 0 || p.y < 0 || p.x >= w || p.y >= h) throw new Error(`pixels 坐标越界：(${p.x},${p.y})`);
    const [r, g, b, a] = parseColor(p.color);
    const o = (p.y * w + p.x) * 4;
    data[o] = r;
    data[o + 1] = g;
    data[o + 2] = b;
    data[o + 3] = a;
  }
  return img;
}

/** `#RRGGBB` / `#RRGGBBAA` → RGBA（配方里的颜色都是这个名字） */
export function parseColor(s) {  const m = /^#([0-9a-fA-F]{6})([0-9a-fA-F]{2})?$/.exec(String(s).trim());
  if (!m) throw new Error(`颜色必须是 #RRGGBB 或 #RRGGBBAA：${JSON.stringify(s)}`);
  const hex = m[1];
  const a = m[2] ? parseInt(m[2], 16) : 255;
  return [parseInt(hex.slice(0, 2), 16), parseInt(hex.slice(2, 4), 16), parseInt(hex.slice(4, 6), 16), a];
}

/**
 * 画椭圆环（`ring` 清理算子）：沿 `ellipse`（环的**中心线**）画 `width` px 宽的描边。
 *
 * 用途：`flat` 把气泡连黑环一起填掉之后，把环重画回来（否则要么环被吃掉、要么平填够不到
 * 贴着环的文字白边）。用 4×4 超采样抗锯齿；`dist ≈ |f| / |∇f|` 是到椭圆的像素距离。
 */
export function drawEllipseRing(img, { cx, cy, rx, ry }, width, color) {
  const { width: w, height: h, data } = img.bitmap;
  const [r, g, b] = color;
  const half = width / 2;
  const x0 = Math.max(0, Math.floor(cx - rx - half - 1));
  const x1 = Math.min(w - 1, Math.ceil(cx + rx + half + 1));
  const y0 = Math.max(0, Math.floor(cy - ry - half - 1));
  const y1 = Math.min(h - 1, Math.ceil(cy + ry + half + 1));
  const N = 4;
  for (let y = y0; y <= y1; y += 1) {
    for (let x = x0; x <= x1; x += 1) {
      let cov = 0;
      for (let sy = 0; sy < N; sy += 1) {
        for (let sx = 0; sx < N; sx += 1) {
          const px = x + (sx + 0.5) / N;
          const py = y + (sy + 0.5) / N;
          const dx = px - cx;
          const dy = py - cy;
          const f = Math.hypot(dx / rx, dy / ry) - 1;
          const gmag = Math.hypot(dx / (rx * rx), dy / (ry * ry));
          const dist = gmag > 1e-9 ? Math.abs(f) / gmag : Math.abs(f);
          if (dist <= half) cov += 1;
        }
      }
      if (!cov) continue;
      const alpha = cov / (N * N);
      const o = (y * w + x) * 4;
      data[o] = Math.round(data[o] * (1 - alpha) + r * alpha);
      data[o + 1] = Math.round(data[o + 1] * (1 - alpha) + g * alpha);
      data[o + 2] = Math.round(data[o + 2] * (1 - alpha) + b * alpha);
      data[o + 3] = Math.max(data[o + 3], Math.round(255 * alpha));
    }
  }
  return img;
}

/**
 * 整块复制：把 `src` 的 `from` 区域 1:1 打到 `img` 的 `to` 左上角。
 * ★ 旧仓那条路径是 `crop(from).resize(to 尺寸, LANCZOS).paste()`；实测用到的场合
 *   **源与目标同尺寸**（SO020 关闭菜单从 SO021 取 154×48 打到 154×48），此时 resize 是恒等，
 *   所以这里只做 1:1 拷贝、并在尺寸不等时**报错**而不是悄悄缩放（缩放插值不可复现）。
 */
export function paste(img, src, from, to) {
  const f = { x0: from.x0, y0: from.y0, x1: from.x1, y1: from.y1 };
  const tw = to.x1 - to.x0 + 1;
  const th = to.y1 - to.y0 + 1;
  const sw = f.x1 - f.x0 + 1;
  const sh = f.y1 - f.y0 + 1;
  if (sw !== tw || sh !== th) {
    throw new Error(`整块复制的源与目标尺寸不同（${sw}×${sh} → ${tw}×${th}）——缩放插值不可复现，请改用 1:1 的源区域`);
  }
  const { width: w, data } = img.bitmap;
  const { width: sw2, data: sdata } = src.bitmap;
  for (let y = 0; y < sh; y += 1) {
    for (let x = 0; x < sw; x += 1) {
      const so = ((f.y0 + y) * sw2 + (f.x0 + x)) * 4;
      const o = ((to.y0 + y) * w + (to.x0 + x)) * 4;
      data[o] = sdata[so];
      data[o + 1] = sdata[so + 1];
      data[o + 2] = sdata[so + 2];
      data[o + 3] = sdata[so + 3];
    }
  }
  return img;
}

/** 从 `orig` 恢复一块（覆盖前面填充/复制的结果） */
export function restore(img, orig, r) {
  const { width: w, data } = img.bitmap;
  const { x0, y0, x1, y1 } = clampRegion(img, r);
  const sdata = orig.bitmap.data;
  for (let y = y0; y <= y1; y += 1) {
    for (let x = x0; x <= x1; x += 1) {
      const o = (y * w + x) * 4;
      data[o] = sdata[o];
      data[o + 1] = sdata[o + 1];
      data[o + 2] = sdata[o + 2];
      data[o + 3] = sdata[o + 3];
    }
  }
  return img;
}

/**
 * `src over dst`（PIL `Image.alpha_composite` 同口径）。
 * 逐像素：`outA = srcA + trunc(dstA*(255-srcA)/255)`；
 * `outC = round((srcC*srcA + trunc(dstC*dstA*(255-srcA)/255)) / outA)`。
 */
export function composeOver(dst, src) {
  const d = dst.bitmap.data;
  const s = src.bitmap.data;
  const n = Math.min(d.length, s.length);
  for (let o = 0; o < n; o += 4) {
    const sa = s[o + 3];
    if (sa === 0) continue;
    const da = d[o + 3];
    const outA = sa + Math.trunc((da * (255 - sa)) / 255);
    if (sa === 255) {
      d[o] = s[o];
      d[o + 1] = s[o + 1];
      d[o + 2] = s[o + 2];
    } else {
      for (let k = 0; k < 3; k += 1) {
        const num = s[o + k] * sa + Math.trunc((d[o + k] * da * (255 - sa)) / 255);
        d[o + k] = Math.round(num / outA);
      }
    }
    d[o + 3] = outA;
  }
  return dst;
}

// ─────────────────────────────────────────────── 拉普拉斯模板清理（SO001 中簇/列用的那条算法）

/** 取块内某像素的 RGB（**丢掉 alpha**：旧仓 numpy 是 `convert('RGB')`，掩码只看颜色） */
const rgbAt = (data, w, x, y) => {
  const o = (y * w + x) * 4;
  return [data[o], data[o + 1], data[o + 2]];
};

/**
 * 按模式找"文字行"的包围盒（旧仓 `so001_clean15.py::find_box` 的逐字等价）。
 *
 * 返回块内坐标 `[rowLo, rowHi, colLo, colHi]`（含端，已按 PAD=2 外扩并夹在 `ix0+1..ix1-1 / iy1-1`）。
 * 找不到返回 `null`（那一块保持原样）—— 旧仓的 `continue` 就是这个语义。
 */
function findTextBox(seg, { ix0, ix1, mode }) {
  const w = seg.width;
  const rows = new Array(seg.height).fill(0);
  for (let y = 0; y < seg.height; y += 1) {
    let s = 0;
    for (let x = ix0; x <= ix1; x += 1) if (seg.mask[y * w + x]) s += 1;
    rows[y] = s;
  }
  const trl = [];
  for (let y = 13; y < 70; y += 1) if (rows[y] > 0) trl.push(y);
  if (!trl.length) return null;
  const runs = [];
  let cur = [trl[0]];
  for (let i = 1; i < trl.length; i += 1) {
    if (trl[i] - cur[cur.length - 1] <= 3) cur.push(trl[i]);
    else { runs.push(cur); cur = [trl[i]]; }
  }
  runs.push(cur);
  let band = runs[0];
  for (const r of runs) if (r.length > band.length) band = r;
  const rowLo = band[0];
  const rowHi = band[band.length - 1];
  const tcol = new Array(seg.width).fill(0);
  for (let x = 0; x < seg.width; x += 1) {
    let s = 0;
    for (let y = rowLo; y <= rowHi; y += 1) if (seg.mask[y * w + x]) s += 1;
    tcol[x] = s;
  }
  const colBody = [];
  for (let x = ix0; x <= ix1; x += 1) if (tcol[x] > 1) colBody.push(x);
  if (!colBody.length) return null;
  const PAD = 2;
  return [
    Math.max(ix0 + 1, rowLo - PAD),
    Math.min(seg.iy1 - 1, rowHi + PAD),
    Math.max(ix0 + 1, Math.min(...colBody) - PAD),
    Math.min(ix1 - 1, Math.max(...colBody) + PAD),
  ];
}

/** 单通道拉普拉斯插值：四边做边界，先给初值再 Jacobi 迭代（旧仓 `laplace_channel` 逐字等价） */
function laplaceChannel(seg, ch, box, iters) {
  const [rowLo, rowHi, colLo, colHi] = box;
  const vt = rowLo - 1;
  const vb = rowHi + 1;
  const cl = colLo - 1;
  const cr = colHi + 1;
  const H = rowHi - rowLo + 1;
  const W = colHi - colLo + 1;
  const px = (x, y) => seg.data[(y * seg.width + x) * 4 + ch];
  const capTop = new Float64Array(W);
  const capBot = new Float64Array(W);
  const capLeft = new Float64Array(H);
  const capRight = new Float64Array(H);
  for (let i = 0; i < W; i += 1) { capTop[i] = px(colLo + i, vt); capBot[i] = px(colLo + i, vb); }
  for (let i = 0; i < H; i += 1) { capLeft[i] = px(cl, rowLo + i); capRight[i] = px(cr, rowLo + i); }
  const c00 = capTop[0];
  const c10 = capTop[W - 1];
  const c01 = capBot[0];
  const c11 = capBot[W - 1];
  const U = new Float64Array(H * W);
  for (let iy = 0; iy < H; iy += 1) {
    const v = (iy + 1) / (H + 1);
    for (let ix = 0; ix < W; ix += 1) {
      const u = (ix + 1) / (W + 1);
      const T = capTop[ix] * (1 - v) + capBot[ix] * v;
      const Lc = capLeft[iy] * (1 - u) + capRight[iy] * u;
      const C = c00 * (1 - u) * (1 - v) + c10 * u * (1 - v) + c01 * (1 - u) * v + c11 * u * v;
      U[iy * W + ix] = T + Lc - C;
    }
  }
  for (let it = 0; it < iters; it += 1) {
    for (let iy = 0; iy < H; iy += 1) {
      for (let ix = 0; ix < W; ix += 1) {
        const up = iy > 0 ? U[(iy - 1) * W + ix] : capTop[ix];
        const dn = iy < H - 1 ? U[(iy + 1) * W + ix] : capBot[ix];
        const lf = ix > 0 ? U[iy * W + ix - 1] : capLeft[iy];
        const rt = ix < W - 1 ? U[iy * W + ix + 1] : capRight[iy];
        U[iy * W + ix] = 0.25 * (up + dn + lf + rt);
      }
    }
  }
  return { U, rowLo, rowHi, colLo, colHi };
}

/** 三种模式的文字掩码（旧仓 `mask_for` 逐字等价；阈值一律照抄） */
const MASKS = {
  warm: (r, g, b) => (r > 140 && g > 80 && b < 130 && r - b > 60) || r + g + b < 250,
  gray: (r, g, b) => (r + g + b) / 3 < 60,
  cyan: (r, g, b) => {
    const cyan = Math.abs(r - 1) < 50 && Math.abs(g - 254) < 22 && Math.abs(b - 255) < 22;
    const white = r > 200 && g > 200 && b > 200;
    return !cyan || white;
  },
};

/**
 * **拉普拉斯模板清理**：在块内自动找出文字包围盒，再用四周颜色做拉普拉斯插值把文字抹掉。
 * `cyan` 模式不插值，直接填纯青 `(1,254,255)`（旧仓原样）。
 *
 * @param {object} img
 * @param {object} r `{x0,y0,w,h, mode:'warm'|'gray'|'cyan', iters?, ix0?, ix1?, iy1?}`
 */
export function laplaceClean(img, r) {
  const { x0, y0, w, h, mode } = r;
  const iters = r.iters ?? (mode === 'gray' || mode === 'warm' ? 700 : 700);
  const ix0 = r.ix0 ?? 7;
  const ix1 = r.ix1 ?? 70;
  const iy1 = r.iy1 ?? 71;
  const main = img.bitmap.data;
  const mainW = img.bitmap.width;
  // 摘出块（含 alpha，插值只动 RGB、alpha 原样保留）
  const segData = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; y += 1) {
    for (let x = 0; x < w; x += 1) {
      const so = ((y0 + y) * mainW + (x0 + x)) * 4;
      segData[(y * w + x) * 4] = main[so];
      segData[(y * w + x) * 4 + 1] = main[so + 1];
      segData[(y * w + x) * 4 + 2] = main[so + 2];
      segData[(y * w + x) * 4 + 3] = main[so + 3];
    }
  }
  const seg = { data: segData, width: w, height: h, iy1, mask: new Uint8Array(w * h) };
  const fn = MASKS[mode];
  if (!fn) throw new Error(`不认识的拉普拉斯模式：${mode}（只认 warm / gray / cyan）`);
  for (let y = 0; y < h; y += 1) {
    for (let x = 0; x < w; x += 1) {
      const [R, G, B] = rgbAt(segData, w, x, y);
      seg.mask[y * w + x] = fn(R, G, B) ? 1 : 0;
    }
  }
  const box = findTextBox(seg, { ix0, ix1, mode });
  if (!box) return { changed: false, box: null };
  const [rowLo, rowHi, colLo, colHi] = box;
  if (mode === 'cyan') {
    for (let y = rowLo; y <= rowHi; y += 1) {
      for (let x = colLo; x <= colHi; x += 1) {
        const o = (y * w + x) * 4;
        segData[o] = 1;
        segData[o + 1] = 254;
        segData[o + 2] = 255;
      }
    }
  } else {
    for (let ch = 0; ch < 3; ch += 1) {
      const { U } = laplaceChannel(seg, ch, box, iters);
      const W = colHi - colLo + 1;
      for (let iy = 0; iy < rowHi - rowLo + 1; iy += 1) {
        for (let ix = 0; ix < W; ix += 1) {
          // numpy 写回 uint8 数组是**截断**（不是四舍五入）
          segData[((rowLo + iy) * w + (colLo + ix)) * 4 + ch] = Math.trunc(U[iy * W + ix]) & 0xff;
        }
      }
    }
  }
  // 写回大图（只写块内，块外逐像素不动）
  for (let y = 0; y < h; y += 1) {
    for (let x = 0; x < w; x += 1) {
      const so = (y * w + x) * 4;
      const o = ((y0 + y) * mainW + (x0 + x)) * 4;
      main[o] = segData[so];
      main[o + 1] = segData[so + 1];
      main[o + 2] = segData[so + 2];
      main[o + 3] = segData[so + 3];
    }
  }
  return { changed: true, box };
}
