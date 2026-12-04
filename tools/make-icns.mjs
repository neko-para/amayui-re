#!/usr/bin/env node
/**
 * tools/make-icns.mjs —— 把仓库里的多尺寸 `.ico` 确定性转成 macOS `.icns`
 *
 * 用途：CMake 构建/安装阶段给 `AmayuiCN.app/Contents/Resources/AppIcon.icns` 供源；
 * ⛔ 不参与发行包模型（package 只读 CMake install tree，不再现场生成图标）。
 *
 * 用法：node tools/make-icns.mjs <input.ico> <output.icns>
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';

import { buildIcns } from './lib/icns.mjs';

const [, , input, output] = process.argv;
if (!input || !output) {
  process.stderr.write('usage: node tools/make-icns.mjs <input.ico> <output.icns>\n');
  process.exit(2);
}

const ico = fs.readFileSync(input);
const built = buildIcns(ico);
if (built.problems.length) {
  for (const p of built.problems) process.stderr.write(`make-icns: ${p}\n`);
  process.exit(1);
}
fs.mkdirSync(path.dirname(output), { recursive: true });
fs.writeFileSync(output, built.buf);
process.stdout.write(`make-icns: ${output} (${built.types.join('/')})\n`);
