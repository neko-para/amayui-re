#!/usr/bin/env node
// Cross-platform iterative analysis pipeline driver (Layer 1 -> Layer 2 loop).
// Fixed output directory: apps/age-engine/out/analysis (no arbitrary out paths).

import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const ENGINE_DIR = path.resolve(__dirname, '..');
const BIN_DIR = path.join(ENGINE_DIR, 'out', 'bin');
const OUT_DIR = path.join(ENGINE_DIR, 'out', 'analysis');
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

const vtablesOut = path.join(OUT_DIR, 'vtables.auto.tsv');
const vtableOverrides = path.join(ENGINE_DIR, 'abi', 'vtable-overrides.tsv');
const dataflowOverrides = path.join(ENGINE_DIR, 'abi', 'dataflow-overrides.tsv');

console.log('[pipeline] Layer 1: vtable scan');
run(exe('age_engine_vtable_scan'), [
  vtablesOut,
  fs.existsSync(vtableOverrides) ? vtableOverrides : '-',
]);

let prevDerived = '-';
let finalDir = OUT_DIR;

for (let round = 1; round <= MAX_ROUNDS; round++) {
  const roundDir = path.join(OUT_DIR, `round_${round}`);
  fs.mkdirSync(roundDir, { recursive: true });
  console.log(`[pipeline] Layer 2: round ${round}/${MAX_ROUNDS}`);
  run(exe('age_engine_dataflow_run'), [
    roundDir,
    vtablesOut,
    fs.existsSync(dataflowOverrides) ? dataflowOverrides : '-',
    prevDerived,
  ]);
  const curDerived = path.join(roundDir, 'derived_facts.auto.tsv');
  finalDir = roundDir;
  if (prevDerived !== '-' && filesEqual(prevDerived, curDerived)) {
    console.log(`[pipeline] Converged on round ${round} (derived_facts unchanged)`);
    break;
  }
  prevDerived = curDerived;
}

console.log('[pipeline] Final artifacts (ready for Layer 3 / Layer 4):');
console.log(`  vtables:          ${vtablesOut}`);
console.log(`  dataflow_targets: ${path.join(finalDir, 'dataflow_targets.auto.tsv')}`);
console.log(`  derived_facts:    ${path.join(finalDir, 'derived_facts.auto.tsv')}`);
