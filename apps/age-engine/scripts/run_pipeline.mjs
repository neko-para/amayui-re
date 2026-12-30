#!/usr/bin/env node
// Cross-platform iterative analysis pipeline driver (Layer 2 loop).
// Fixed output directory: apps/age-engine/generated/analysis (no arbitrary out paths).

import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const ENGINE_DIR = path.resolve(__dirname, '..');
const BIN_DIR = path.join(ENGINE_DIR, 'out', 'bin');
const OUT_DIR = path.join(ENGINE_DIR, 'generated', 'analysis');
const MAX_ROUNDS = 3;

const exe = (name) => path.join(BIN_DIR, process.platform === 'win32' ? `${name}.exe` : name);

function run(bin, args) {
  const res = spawnSync(bin, args, { stdio: 'inherit' });
  if (res.error) {
    console.error(`[pipeline] failed to launch ${bin}: ${res.error.message}`);
    process.exit(1);
  }
  if (res.status !== 0) {
    process.exit(res.status ?? 1);
  }
}

function filesEqual(a, b) {
  if (!fs.existsSync(a) || !fs.existsSync(b)) return false;
  return fs.readFileSync(a).equals(fs.readFileSync(b));
}

fs.mkdirSync(OUT_DIR, { recursive: true });

const pePath = path.resolve(ENGINE_DIR, '..', '..', 'corpus', 'assets', 'age', 'AGE.EXE__dumped.sectfix.EXE');
const abiDir = path.join(ENGINE_DIR, 'abi');

console.log('[pipeline] Layer 2: unified constraint dataflow');
run(exe('age_engine_unified_dataflow_run'), [
  '--pe', pePath,
  '--abi-dir', abiDir,
  '--out-dir', OUT_DIR,
]);

console.log('[pipeline] Final artifacts (ready for Layer 3 / Layer 4):');
console.log(`  regions:     ${path.join(OUT_DIR, 'regions.tsv')}`);
console.log(`  fields:      ${path.join(OUT_DIR, 'fields.tsv')}`);
console.log(`  fn_ptrs:     ${path.join(OUT_DIR, 'fn_ptrs.tsv')}`);
console.log(`  abi_summary: ${path.join(OUT_DIR, 'abi_summary.tsv')}`);
console.log(`  diagnostics: ${path.join(OUT_DIR, 'diagnostics.tsv')}`);
