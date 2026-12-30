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

const dataflowOverrides = path.join(ENGINE_DIR, 'abi', 'dataflow-overrides.tsv');
const pePath = path.resolve(ENGINE_DIR, '..', '..', 'corpus', 'assets', 'age', 'AGE.EXE__dumped.sectfix.EXE');
const entriesPath = path.join(ENGINE_DIR, 'abi', 'entries-v2.tsv');
const rangesPath = path.join(ENGINE_DIR, 'abi', 'group-ranges.tsv');

let prevDerived = '-';
let finalDir = OUT_DIR;

for (let round = 1; round <= MAX_ROUNDS; round++) {
  const roundDir = path.join(OUT_DIR, `round_${round}`);
  fs.mkdirSync(roundDir, { recursive: true });
  console.log(`[pipeline] Layer 2: round ${round}/${MAX_ROUNDS}`);
  run(exe('age_engine_dataflow_run'), [
    roundDir,
    '-',
    fs.existsSync(dataflowOverrides) ? dataflowOverrides : '-',
    prevDerived,
    fs.existsSync(pePath) ? pePath : '-',
    fs.existsSync(entriesPath) ? entriesPath : '-',
    fs.existsSync(rangesPath) ? rangesPath : '-',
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
console.log(`  dataflow_targets:  ${path.join(finalDir, 'dataflow_targets.auto.tsv')}`);
console.log(`  derived_facts:     ${path.join(finalDir, 'derived_facts.auto.tsv')}`);
console.log(`  types:             ${path.join(finalDir, 'types.auto.tsv')}`);
console.log(`  dataflow_warnings: ${path.join(finalDir, 'dataflow_warnings.auto.tsv')}`);
