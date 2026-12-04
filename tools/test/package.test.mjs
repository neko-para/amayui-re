/** @env pure @kind gate @why 打包链把不可执行 / 缺件 / 错落点 / 半包当成成功（玩家双击无效或拿到残包） */
/**
 * tools/test/package.test.mjs — 发行打包链（`tools/lib/package.mjs` + `tools/package.mjs`）的守卫
 *
 * 覆盖 analysis §6.3 的 a–i：
 *   a 缺件 ⇒ exit 1 且一个文件都不落 · b 确定性（zip / manifest 同字节）· c manifest sha/size 与文件一致
 *   d mac exec 位 0755 + Unix made-by · e 默认落点 dist/release
 *   f install tree 缺入口不回退（构建树 / out/tests 里的 GUI 二进制都不算）
 *   g win64 缺 install tree 入口 ⇒ 名点 AGE-CN.exe · h `all` 原子 · i 不碰别人的落点
 *
 * ★ 夹具全部合成：假 Mach-O / PE（mac 探针注入、win 走真 PE 解析；不跑 otool）、
 *   真 patch（extractEntry/savePatch 造的 1 支脚本）、哑 AGF/字体/AGE/AGERC、真 256×256 DIB 图标。
 * ★ 发行入口的夹具放在 **installRoot**（mac: AmayuiCN.app/Contents/MacOS/{AGE-CN,core dylib}；
 *   win: AGE-CN.exe），⛔ 不再往 buildDir 放 emulator-lift-gui / 不再用 --exe。
 * ★ 不断言真实包体积 / 件数；只断言"由真源算出来"的集合与固定模式表。
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { assemble } from '@amayui/age-format/src/asm/index.mts';
import { extractEntry, mapperContext, savePatch } from '../lib/patch.mjs';
import { listRecipes } from '../lib/ui-bake/recipe.mjs';
import { sha256buf } from '../lib/fsx.mjs';
import { REPO_ROOT } from '../lib/paths.mjs';
import {
  DEFAULT_PACKAGE_OUT_DIR,
  defaultProbe,
  describe,
  installEntryPath,
  installEntryRel,
  loadContext,
  planPackage,
  resolveOutDir,
  summarizePlan,
  writePackage,
} from '../lib/package.mjs';
import { buildIcns, readIcns } from '../lib/icns.mjs';
import { buildZip, readZipEntries } from '../lib/zip.mjs';
import { main as packageMain } from '../package.mjs';

// ─────────────────────────────────────────────────────────── 夹具

const HEAD = ['==Binary Information - do not edit==', 'signature = SYS4450 ', 'local_vars = { f 1 1 6 1 2 }', '====', ''];
const mkScript = (rows) => assemble([...HEAD, ...rows, ''].join('\n'));

const CHANGELOG = ['# 模拟器更新记录（CHANGELOG）', '', '## v9.9（开发中）', '', '- [新翻译][LOOSE] 合成夹具。', ''].join('\n');

const AMAYUI = {
  schema: 1,
  _readme: ['合成夹具：字段语义见 pnpm tools package describe。'],
  game_dir: '',
  exe: 'resources/age/AGE.EXE',
  bundle_dir: 'resources',
  appdata: { mode: 'custom', path: 'AppData' },
  present: 'window',
  audio: { mode: 'sdl', sound: true },
  font: { face: 'fonts/Amayui-CN_cnjp.ttf' },
  plugins: { disabled: [], user_enabled: [] },
};

const PLUGIN_ENTRY_TEXT = 'export const demo = "随包插件夹具";\n';
const PLUGIN_SETTINGS_TEXT = 'export function boolSetting() { return true; }\n';
const PLUGIN_LIB_TEXT = 'export const helper = 1;\n';

/** 合成一张 256×256 的 32bpp DIB `.ico`（本仓真实图标也是 DIB；没有 PNG 载荷） */
function makeIco() {
  const w = 256;
  const h = 256;
  const px = Buffer.alloc(w * h * 4);
  for (let y = 0; y < h; y += 1) {
    for (let x = 0; x < w; x += 1) {
      const o = (y * w + x) * 4;
      px[o] = (x * 7) & 0xff; // B
      px[o + 1] = (y * 3) & 0xff; // G
      px[o + 2] = ((x + y) * 5) & 0xff; // R
      px[o + 3] = 255;
    }
  }
  const mask = Buffer.alloc(Math.floor((w + 31) / 32) * 4 * h);
  const dib = Buffer.alloc(40 + px.length + mask.length);
  dib.writeUInt32LE(40, 0);
  dib.writeInt32LE(w, 4);
  dib.writeInt32LE(h * 2, 8); // XOR + AND
  dib.writeUInt16LE(1, 12);
  dib.writeUInt16LE(32, 14);
  dib.writeUInt32LE(0, 16); // BI_RGB
  dib.writeUInt32LE(px.length, 20);
  px.copy(dib, 40);
  const ico = Buffer.alloc(6 + 16 + dib.length);
  ico.writeUInt16LE(0, 0);
  ico.writeUInt16LE(1, 2);
  ico.writeUInt16LE(1, 4);
  const at = 6;
  ico[at] = 0; // 256
  ico[at + 1] = 0; // 256
  ico.writeUInt16LE(1, at + 4);
  ico.writeUInt16LE(32, at + 6);
  ico.writeUInt32LE(dib.length, at + 8);
  ico.writeUInt32LE(6 + 16, at + 12);
  dib.copy(ico, 6 + 16);
  return ico;
}

const MACHO64 = Buffer.from([0xcf, 0xfa, 0xed, 0xfe, 0x0c, 0x00, 0x00, 0x01, 0, 0, 0, 0]);

/**
 * 合成一个 **PE32+ x64**（`ImageBase` 缺省 = `0x140000000` —— MSVC / lld 的真实默认值）。
 *
 * ★ 这是 P0-1 的守卫夹具：旧 `peMap` 先 `ea >>> 0` 再减 ImageBase，高基址下 RVA 变负 ⇒
 * `readPeInfo` 的导入表恒空（win zip 不带 DLL 却 exit 0）。这里让 `readPeInfo` 走**真探针**，
 * 不注入假探针 —— 判据必须落在"地址算术"上，不是落在测试自己的伪造上。
 */
function makePe32Plus({ imageBase = 0x140000000, imports = [] } = {}) {
  const peAt = 0x80;
  const optSize = 0xf0;
  const opt = peAt + 24;
  const table = opt + optSize;
  const rawPtr = 0x400;
  const rawSize = 0x400;
  const secVa = 0x1000;
  const buf = Buffer.alloc(rawPtr + rawSize);
  const off = (rva) => rawPtr + (rva - secVa);
  buf.write('MZ', 0, 'latin1');
  buf.writeUInt32LE(peAt, 0x3c);
  buf.write('PE\0\0', peAt, 'latin1');
  buf.writeUInt16LE(0x8664, peAt + 4); // Machine = x64
  buf.writeUInt16LE(1, peAt + 6); // NumberOfSections
  buf.writeUInt16LE(optSize, peAt + 20); // SizeOfOptionalHeader
  buf.writeUInt16LE(0x20b, opt); // PE32+
  buf.writeBigUInt64LE(BigInt(imageBase), opt + 24); // ImageBase（u64）
  buf.writeUInt32LE(secVa, table + 12); // VirtualAddress（RVA）
  buf.writeUInt32LE(rawSize, table + 16); // SizeOfRawData
  buf.writeUInt32LE(rawPtr, table + 20); // PointerToRawData

  if (imports.length) {
    // 数据目录（导入表）在可选头 +112；目录项 +8 = RVA
    buf.writeUInt32LE(secVa, opt + 112 + 8);
    buf.writeUInt32LE(imports.length * 20, opt + 112 + 12);
    imports.forEach((module, i) => {
      const d = secVa + i * 20;
      const nameRva = secVa + 0x100 + i * 0x30;
      const thunkRva = secVa + 0x200 + i * 0x10;
      buf.writeUInt32LE(0, off(d)); // OriginalFirstThunk（0 ⇒ 用 FirstThunk）
      buf.writeUInt32LE(0, off(d + 4));
      buf.writeUInt32LE(0, off(d + 8));
      buf.writeUInt32LE(nameRva, off(d + 12));
      buf.writeUInt32LE(thunkRva, off(d + 16));
      buf.write(`${module}\0`, off(nameRva), 'latin1');
      buf.writeBigUInt64LE(BigInt(secVa + 0x300), off(thunkRva)); // 非零 thunk ⇒ 继续下一条描述符
    });
  }
  return buf;
}

/** 假探针：不跑 otool；minOs 用父级裁决的 12.0 */
const fakeProbe = () => ({ format: 'macho', arch: 'arm64', minOs: '12.0', deps: [], imports: [], problems: [] });

/** 完整 install tree `.app` 夹具：Info.plist / AppIcon.icns / _CodeSignature 都由 CMake install 产出 */
const INSTALL_PLIST = [
  '<?xml version="1.0" encoding="UTF-8"?>',
  '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">',
  '<plist version="1.0">',
  '<dict>',
  '\t<key>CFBundleExecutable</key>',
  '\t<string>AGE-CN</string>',
  '\t<key>CFBundleIconFile</key>',
  '\t<string>AppIcon</string>',
  '\t<key>LSMinimumSystemVersion</key>',
  '\t<string>12.0</string>',
  '\t<key>AmayuiFixtureMarker</key>',
  '\t<string>install-tree</string>',
  '</dict>',
  '</plist>',
  '',
].join('\n');
const INSTALL_ICNS = Buffer.concat([Buffer.from('icns', 'latin1'), Buffer.from('cmake-install-tree-icon\n', 'latin1')]);
const INSTALL_SIGNATURE = 'cmake-install-signature\n';

/**
 * 把 CMake install tree 的**完整已签 app** 铺进夹具：入口 + core dylib + Info.plist + 图标 +
 * `_CodeSignature`。package 必须整棵复制（⛔ 不重写任一文件、⛔ 不重签）。
 */
function writeInstallApp(f) {
  const contents = path.join(f.install, 'AmayuiCN.app', 'Contents');
  fs.mkdirSync(path.join(contents, 'Resources'), { recursive: true });
  fs.mkdirSync(path.join(contents, '_CodeSignature'), { recursive: true });
  fs.writeFileSync(f.macExe, MACHO64);
  fs.writeFileSync(f.coreDylib, MACHO64);
  fs.writeFileSync(path.join(contents, 'Info.plist'), INSTALL_PLIST);
  fs.writeFileSync(path.join(contents, 'Resources', 'AppIcon.icns'), INSTALL_ICNS);
  fs.writeFileSync(path.join(contents, '_CodeSignature', 'CodeResources'), INSTALL_SIGNATURE);
  fs.writeFileSync(path.join(contents, 'Resources', 'install-tree.txt'), 'CMake install tree\n');
}

function makeFixture() {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'package-test-'));
  const f = {
    root,
    build: path.join(root, 'build'),
    // ★ 发行入口只从这里读（CMake install tree）。夹具不把它放在 buildDir 里。
    install: path.join(root, 'gui-stage'),
    appMacOS: path.join(root, 'gui-stage', 'AmayuiCN.app', 'Contents', 'MacOS'),
    macExe: path.join(root, 'gui-stage', 'AmayuiCN.app', 'Contents', 'MacOS', 'AGE-CN'),
    coreDylib: path.join(root, 'gui-stage', 'AmayuiCN.app', 'Contents', 'MacOS', 'libemulator-lift-aot-core.dylib'),
    winExe: path.join(root, 'gui-stage', 'AGE-CN.exe'),
    app: path.join(root, 'app'),
    base: path.join(root, 'gameInstall'),
    agfDir: path.join(root, 'agf'),
    fonts: path.join(root, 'fonts'),
    ageDir: path.join(root, 'age'),
    age: path.join(root, 'age', 'AGE.EXE'),
    agerc: path.join(root, 'agerc', 'AGERC.DLL'),
    releaseDir: path.join(root, 'release'),
    patch: path.join(root, 'patch.json'),
    out: path.join(root, 'dist', 'release'),
  };
  for (const d of [
    f.build,
    path.join(f.build, 'aot'),
    f.appMacOS,
    path.join(f.install, 'AmayuiCN.app', 'Contents', 'Resources'),
    f.app,
    f.base,
    f.agfDir,
    f.fonts,
    f.ageDir,
    path.dirname(f.agerc),
    f.releaseDir,
  ]) {
    fs.mkdirSync(d, { recursive: true });
  }

  // 随包插件源树（entry 相对 f.app；打包后是 resources/plugins/**）
  const pluginSrc = path.join(f.app, 'scripts', 'plugins');
  fs.mkdirSync(path.join(pluginSrc, 'lib', 'nested'), { recursive: true });
  fs.writeFileSync(path.join(pluginSrc, 'demo-plugin.ts'), PLUGIN_ENTRY_TEXT);
  fs.writeFileSync(path.join(pluginSrc, 'settings.ts'), PLUGIN_SETTINGS_TEXT);
  fs.writeFileSync(path.join(pluginSrc, 'lib', 'helper.ts'), PLUGIN_LIB_TEXT);
  fs.writeFileSync(path.join(pluginSrc, 'lib', 'nested', 'deep.ts'), PLUGIN_LIB_TEXT);
  fs.writeFileSync(
    path.join(f.releaseDir, 'plugins.json'),
    `${JSON.stringify({ schema: 1, plugins: [{ id: 'demo-plugin', name: 'Demo', entry: 'scripts/plugins/demo-plugin.ts' }] }, null, 2)}\n`,
  );

  // 基线 + patch（用真提取器造条目，不手写 ops）
  const baseBin = mkScript(['i1f4', 'comment "hello"', 'i258 3 1']);
  const tgtBin = mkScript(['i1f4', 'comment "world"', 'i258 4 1', 'i258 5 1']);
  fs.writeFileSync(path.join(f.base, 'LOOSE.BIN'), baseBin);
  const { mapper, subsSha } = mapperContext();
  const entry = extractEntry(baseBin, tgtBin, mapper);
  assert.equal(
    savePatch(
      { schemaVersion: 1, subsSha, scripts: { 'LOOSE.BIN': { baseSha: entry.baseSha, resultSha: entry.resultSha, ...(entry.header ? { header: entry.header } : {}), ops: entry.ops } } },
      f.patch,
    ).ok,
    true,
  );

  // AGF 铺满真配方集合；字体两份；AGE 假 MZ；AGERC 只为让 collectChanged 不报缺件（包内会显式丢弃）
  f.allBlocks = listRecipes();
  for (const b of f.allBlocks) fs.writeFileSync(path.join(f.agfDir, `${b}.AGF`), Buffer.from(`AGF:${b}`));
  fs.writeFileSync(path.join(f.fonts, 'Amayui-CN_cnjp.ttf'), Buffer.concat([Buffer.from([0, 1, 0, 0]), Buffer.from('regular')]));
  fs.writeFileSync(path.join(f.fonts, 'Amayui-CN_cnjp-Bold.ttf'), Buffer.concat([Buffer.from([0, 1, 0, 0]), Buffer.from('bold')]));
  fs.writeFileSync(path.join(f.fonts, 'SarasaGothicSC-Regular.ttf'), Buffer.from('上游基底，不进包'));
  const ageBuf = Buffer.concat([Buffer.from('MZ'), Buffer.alloc(64, 0x41)]);
  fs.writeFileSync(f.age, ageBuf);
  fs.writeFileSync(path.join(f.build, 'aot', 'lift_pin.h'), `#define LIFT_AOT_PIN_SHA256 "${sha256buf(ageBuf)}"\n`);

  // 发行入口 = install tree 里**完整且已签**的 `.app`（假 Mach-O；探针注入）。
  // 额外放 `_CodeSignature` / `install-tree.txt`，用来证明 package 复制的是整棵树、且不重签。
  writeInstallApp(f);

  // 产品文本
  fs.writeFileSync(path.join(f.releaseDir, 'CHANGELOG.md'), CHANGELOG);
  fs.writeFileSync(path.join(f.releaseDir, 'amayui.json'), `${JSON.stringify(AMAYUI, null, 2)}\n`);
  fs.writeFileSync(path.join(f.releaseDir, '安装说明-模拟器.md'), '# 模拟器安装说明\n\n1. 解压\n2. 双击\n');
  fs.writeFileSync(path.join(f.releaseDir, '安装说明.md'), '# 补丁包安装说明（**不该**进模拟器包）\n');
  fs.writeFileSync(f.agerc, Buffer.from('AGERC'));
  return f;
}

const withFixture = (fn) => {
  const f = makeFixture();
  try {
    return fn(f);
  } finally {
    fs.rmSync(f.root, { recursive: true, force: true });
  }
};

const argsFor = (f, { platform = 'macos-arm64', extra = [] } = {}) => [
  '--build', '--platform', platform,
  '--build-dir', f.build,
  '--install-root', f.install,
  '--app-dir', f.app,
  '--out', f.out,
  '--patch', f.patch,
  '--agf-dir', f.agfDir,
  '--agerc', f.agerc,
  '--fonts', f.fonts,
  '--age', f.age,
  '--release-dir', f.releaseDir,
  '--base', f.base,
  ...extra,
];

const run = (fn) => {
  const out = process.stdout.write.bind(process.stdout);
  const err = process.stderr.write.bind(process.stderr);
  process.stdout.write = () => true;
  process.stderr.write = () => true;
  try {
    return fn();
  } finally {
    process.stdout.write = out;
    process.stderr.write = err;
  }
};

const capture = (fn) => {
  let out = '';
  const write = process.stdout.write.bind(process.stdout);
  const err = process.stderr.write.bind(process.stderr);
  process.stdout.write = (s) => { out += s; return true; };
  process.stderr.write = () => true;
  try {
    const code = fn();
    return { code, out };
  } finally {
    process.stdout.write = write;
    process.stderr.write = err;
  }
};

const outIsEmpty = (f) => !fs.existsSync(f.out) || fs.readdirSync(f.out).length === 0;
const distName = (platform = 'macos-arm64') => `AmayuiCN-v9.9-dev-${platform}`;
const versionDir = (f) => path.join(f.out, 'v9.9');
const distRoot = (f, platform = 'macos-arm64') => path.join(versionDir(f), platform, distName(platform));
const zipPath = (f, platform = 'macos-arm64') => path.join(versionDir(f), `${distName(platform)}.zip`);

/** 跑一次 build --write（夹具注入 probe / external:false ⇒ 不跑 otool / ditto） */
const build = (f, opts = {}) => {
  const args = [...argsFor(f, opts), '--write'];
  return run(() => packageMain(args, { probe: fakeProbe, external: false }));
};

/** 纯模型上下文（plan / write 的直连用例用） */
const ctxFor = (f, { platform = 'macos-arm64', probe = fakeProbe } = {}) =>
  loadContext({
    platform, buildDir: f.build, installRoot: f.install, appDir: f.app, out: f.out,
    patch: f.patch, agfDir: f.agfDir, agerc: f.agerc, fonts: f.fonts,
    age: f.age, releaseDir: f.releaseDir, base: f.base, external: false, probe,
  });

// ─────────────────────────────────────────────────────────── a / f / g / h：红灯且一个文件都不落

test('★ a：缺 AGE / AGF / 字体 / 版本节 ⇒ exit 1 且一个文件都不落', () => {
  const cases = [
    ['AGE', (f) => fs.rmSync(f.age)],
    ['AGF', (f) => fs.rmSync(path.join(f.agfDir, 'SO001.AGF'))],
    ['字体', (f) => fs.rmSync(path.join(f.fonts, 'Amayui-CN_cnjp.ttf'))],
    ['版本节', (f) => fs.writeFileSync(path.join(f.releaseDir, 'CHANGELOG.md'), '# 没有版本节\n')],
  ];
  for (const [label, mutate] of cases) {
    withFixture((f) => {
      mutate(f);
      assert.equal(build(f), 1, `${label} 缺件必须 exit 1`);
      assert.ok(outIsEmpty(f), `${label} 缺件时**一个文件都不落**（实际：${fs.existsSync(f.out) ? fs.readdirSync(f.out) : '不存在'}）`);
    });
  }
});

test('★ f：install tree 缺入口 ⇒ exit 1，problems 点名确定路径，且不回退构建树', () => {
  withFixture((f) => {
    fs.rmSync(f.macExe);
    // 构建树里放"看起来像入口"的诱饵 —— 打包器⛔ 不许看它们
    fs.writeFileSync(path.join(f.build, 'emulator-lift-gui'), MACHO64);
    fs.mkdirSync(path.join(f.build, 'tests'), { recursive: true });
    fs.writeFileSync(path.join(f.build, 'tests', 'emulator-lift-gui'), MACHO64);
    fs.writeFileSync(path.join(f.build, 'emulator-lift-aot'), MACHO64);

    assert.equal(build(f), 1);
    assert.ok(outIsEmpty(f));
    const plan = planPackage(ctxFor(f));
    assert.ok(plan.problems.some((p) => /缺发行入口/.test(p)), plan.problems.join('; '));
    assert.ok(plan.problems.some((p) => /AGE-CN/.test(p)), plan.problems.join('; '));
    assert.equal(plan.entries.length, 1);
    assert.equal(plan.entries[0].exePath, f.macExe, '只认 install tree 的确定路径');
    assert.ok(!fs.existsSync(path.join(f.install, 'AGE-CN')), '不回退 install root 根目录');
  });
});

test('★ installRoot 是唯一入口：--exe / --sign / --no-sign 都已删除', () => {
  withFixture((f) => {
    // 入口在场时，plan 的入口仍只来自 installRoot（不是 buildDir 的诱饵）
    fs.writeFileSync(path.join(f.build, 'emulator-lift-gui'), MACHO64);
    fs.mkdirSync(path.join(f.build, 'tests'), { recursive: true });
    fs.writeFileSync(path.join(f.build, 'tests', 'emulator-lift-gui'), MACHO64);
    const ctx = ctxFor(f);
    assert.equal(ctx.installRoot, path.resolve(f.install));
    assert.ok(!('exeOverride' in ctx), '模型不再有 exeOverride');
    const plan = planPackage(ctx);
    assert.equal(plan.ok, true, plan.problems.join('; '));
    assert.equal(plan.entries[0].exePath, f.macExe);
    assert.equal(plan.entries[0].installRoot, path.resolve(f.install));

    // 缺省 install root = <build-dir>/gui-stage
    const dflt = loadContext({ platform: 'macos-arm64', buildDir: f.build, external: false, probe: fakeProbe });
    assert.equal(dflt.installRoot, path.join(path.resolve(f.build), 'gui-stage'));

    // 旧逃生口 / 签名开关全部是未知选项 ⇒ 用法错误（exit 2）
    for (const bad of [['--exe', f.macExe], ['--sign'], ['--no-sign']]) {
      assert.equal(run(() => packageMain([...argsFor(f), ...bad], { probe: fakeProbe, external: false })), 2, `${bad.join(' ')} 必须被拒`);
    }
  });
});

test('★ g：install tree 没有 Windows 入口 ⇒ --platform win64 exit 1，problems 点名 AGE-CN.exe', () => {
  withFixture((f) => {
    const plan = planPackage(ctxFor(f, { platform: 'win64' }));
    assert.equal(plan.ok, false);
    assert.ok(plan.problems.some((p) => /AGE-CN\.exe/.test(p)), plan.problems.join('; '));
    assert.equal(build(f, { platform: 'win64' }), 1);
    assert.ok(outIsEmpty(f));
  });
});

/**
 * ★ P0-1 成功路径守卫：`ImageBase=0x140000000` 的 PE32+ **必须**算出非空导入闭包，
 * 并真的把 DLL 写进 win zip。旧 `peMap` 会把它读成 0 导入、zip 里只有 exe 且 exit 0。
 */
test('★ g2：win64 高基址 PE32+ 的导入闭包非空（DLL 真的进 zip）', () => {
  withFixture((f) => {
    // 入口在 install tree；DLL 闭包仍从 buildDir 收（vcpkg 依赖在那边）。
    fs.writeFileSync(f.winExe, makePe32Plus({ imports: ['SDL3.dll'] }));
    fs.writeFileSync(path.join(f.build, 'SDL3.dll'), makePe32Plus({ imports: [] }));

    // 先直接看模型：导入探针必须走真 PE 解析（不注入 fakeProbe）
    const plan = planPackage(ctxFor(f, { platform: 'win64', probe: defaultProbe }));
    assert.equal(plan.ok, true, plan.problems.join('; '));
    assert.equal(plan.entries[0].exePath, f.winExe, 'win 入口必须来自 install tree');
    assert.deepEqual(plan.entries[0].dlls.map((d) => d.name), ['SDL3.dll'], '高基址 PE 的导入闭包必须非空');

    const code = run(() =>
      packageMain([...argsFor(f, { platform: 'win64' }), '--write'], { probe: defaultProbe, external: false }),
    );
    assert.equal(code, 0);
    const zip = readZipEntries(fs.readFileSync(zipPath(f, 'win64')));
    assert.ok(zip.some((e) => e.name === `${distName('win64')}/AGE-CN.exe`), 'win zip 必须有 AGE-CN.exe');
    assert.ok(zip.some((e) => e.name === `${distName('win64')}/SDL3.dll`), '★ 导入闭包里的 DLL 必须真的进 zip');
  });
});

test('★ h：--platform all 是原子的（mac 齐、win 缺 ⇒ 两平台都不落）', () => {
  withFixture((f) => {
    assert.equal(build(f, { platform: 'all' }), 1);
    assert.equal(fs.existsSync(versionDir(f)), false, 'all 失败 ⇒ 版本目录都不许出现');
    assert.equal(fs.existsSync(zipPath(f, 'macos-arm64')), false);
    assert.equal(fs.existsSync(zipPath(f, 'win64')), false);
    assert.ok(outIsEmpty(f));
  });
});

// ─────────────────────────────────────────────────────────── P2：稳健性 / 严格性

test('★ P2-2：plan 之后主可执行消失 ⇒ 写入口硬红，且一个文件都不落', () => {
  withFixture((f) => {
    const ctx = ctxFor(f);
    const plan = planPackage(ctx);
    assert.equal(plan.ok, true, plan.problems.join('; '));
    fs.rmSync(f.macExe); // plan 保证过它在场；写之前被删掉
    const res = writePackage(ctx, plan);
    assert.equal(res.ok, false, '主可执行不在 ⇒ 不许静默产出无主可执行的包');
    assert.ok(res.problems.some((p) => /主可执行/.test(p)), res.problems.join('; '));
    assert.ok(outIsEmpty(f), '失败时一个文件都不落');
  });
});

test('★ mac：plan 之后 core dylib / Info.plist 消失 ⇒ 写入口硬红，且一个文件都不落', () => {
  withFixture((f) => {
    const ctx = ctxFor(f);
    const plan = planPackage(ctx);
    assert.equal(plan.ok, true, plan.problems.join('; '));

    fs.rmSync(f.coreDylib);
    const noCore = writePackage(ctx, plan);
    assert.equal(noCore.ok, false);
    assert.ok(noCore.problems.some((p) => /libemulator-lift-aot-core\.dylib/.test(p)), noCore.problems.join('; '));
    assert.ok(outIsEmpty(f));

    writeInstallApp(f);
    const plan2 = planPackage(ctx);
    assert.equal(plan2.ok, true, plan2.problems.join('; '));
    fs.rmSync(path.join(f.install, 'AmayuiCN.app', 'Contents', 'Info.plist'));
    const noPlist = writePackage(ctx, plan2);
    assert.equal(noPlist.ok, false);
    assert.ok(noPlist.problems.some((p) => /Info\.plist/.test(p)), noPlist.problems.join('; '));
    assert.ok(outIsEmpty(f));
  });
});

test('★ P2-1：备份清理失败只 warning，不能把已成功的替换报成失败', () => {
  withFixture((f) => {
    const ctx = ctxFor(f);
    const first = writePackage(ctx, planPackage(ctx));
    assert.equal(first.ok, true, first.problems?.join('; '));

    const origRm = fs.rmSync;
    fs.rmSync = (p, opts) => {
      if (String(p).includes('.bak-')) {
        const err = new Error(`EIO: 模拟旧产物被占用 ${p}`);
        err.code = 'EIO';
        throw err;
      }
      return origRm(p, opts);
    };
    let second;
    try {
      second = writePackage(ctx, planPackage(ctx));
    } finally {
      fs.rmSync = origRm;
    }
    assert.equal(second.ok, true, '★ 新包已经换上去 ⇒ 清理备份失败必须仍算成功');
    assert.ok(second.warnings.some((w) => /备份清理失败/.test(w)), '清理失败要留下 warning');
    assert.ok(fs.existsSync(zipPath(f)), '新 zip 必须在盘上');
  });
});

test('★ P2-5：AGERC 缺件不阻塞 package（它本来就不进包）', () => {
  withFixture((f) => {
    fs.rmSync(f.agerc);
    assert.equal(build(f), 0, 'package 不该为一个不 bundle 的件停产');
  });
});

test('★ AGE pin：AGE.EXE 的 sha 与 out/aot/lift_pin.h 不符 ⇒ exit 1 且不落盘', () => {
  withFixture((f) => {
    fs.writeFileSync(path.join(f.build, 'aot', 'lift_pin.h'), `#define LIFT_AOT_PIN_SHA256 "${'0'.repeat(64)}"\n`);
    assert.equal(build(f), 1);
    assert.ok(outIsEmpty(f));
    const plan = planPackage(ctxFor(f));
    assert.ok(plan.problems.some((p) => /pin 不符/.test(p)), plan.problems.join('; '));
  });
});

test('★ P2-4：amayui.json 镜像运行期严格载入器（未知键 / system / 值域 ⇒ 红）', () => {
  withFixture((f) => {
    const cfgPath = path.join(f.releaseDir, 'amayui.json');
    const writeCfg = (doc) => fs.writeFileSync(cfgPath, `${JSON.stringify(doc, null, 2)}\n`);
    const cases = [
      ['appdata.mode=system（v1 未实现）', { ...AMAYUI, appdata: { ...AMAYUI.appdata, mode: 'system' } }],
      ['appdata.mode=install（发行版不支持）', { ...AMAYUI, appdata: { ...AMAYUI.appdata, mode: 'install' } }],
      ['未知顶层键', { ...AMAYUI, not_a_key: 1 }],
      ['未知 appdata 键', { ...AMAYUI, appdata: { ...AMAYUI.appdata, oops: 1 } }],
      ['未知 audio 键', { ...AMAYUI, audio: { ...AMAYUI.audio, oops: 1 } }],
      ['未知 font 键', { ...AMAYUI, font: { ...AMAYUI.font, size: 1 } }],
      ['present 值域', { ...AMAYUI, present: 'gui' }],
      ['audio.mode 值域', { ...AMAYUI, audio: { mode: 'wasapi', sound: true } }],
      ['audio.sound 不是布尔', { ...AMAYUI, audio: { mode: 'sdl', sound: 'yes' } }],
      ['schema≠1', { ...AMAYUI, schema: 2 }],
    ];
    for (const [label, doc] of cases) {
      writeCfg(doc);
      const plan = planPackage(ctxFor(f));
      assert.equal(plan.ok, false, `${label} 必须被打包侧拒绝（载入器会硬错）`);
    }
    writeCfg(AMAYUI);
    assert.equal(planPackage(ctxFor(f)).ok, true, '合法模板必须仍通过');
  });
});

test('★ P2-3：系统 DLL / VC 运行库前缀不判"缺 DLL"', () => {
  withFixture((f) => {
    fs.writeFileSync(
      f.winExe,
      makePe32Plus({ imports: ['dxva2.dll', 'evr.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140_1.dll', 'SDL3.dll'] }),
    );
    fs.writeFileSync(path.join(f.build, 'SDL3.dll'), makePe32Plus({ imports: [] }));
    const plan = planPackage(ctxFor(f, { platform: 'win64', probe: defaultProbe }));
    assert.equal(plan.ok, true, plan.problems.join('; '));
    assert.deepEqual(plan.entries[0].dlls.map((d) => d.name), ['SDL3.dll']);
    assert.ok(plan.warnings.some((w) => /VC 运行库/.test(w)), 'VC 运行库必须只 warn');
  });
});

test('★ P2-7：minos > 12.0 只 warn（Info.plist 由 CMake install 产出）', () => {
  withFixture((f) => {
    const plan = planPackage(ctxFor(f, { probe: () => ({ ...fakeProbe(), minOs: '26.0' }) }));
    assert.equal(plan.ok, true, plan.problems.join('; '));
    assert.ok(plan.warnings.some((w) => /minos 26\.0/.test(w)), 'minos > 12.0 必须 warning');
  });
});

// ─────────────────────────────────────────────────────────── e：默认落点 / 唯一入口函数

test('★ installEntryRel / installEntryPath：三平台确定路径（唯一入口函数）', () => {
  assert.equal(installEntryRel('macos-arm64'), 'AmayuiCN.app/Contents/MacOS/AGE-CN');
  assert.equal(installEntryRel('win64'), 'AGE-CN.exe');
  // linux 不产包，但路径规则一致（任务契约）
  assert.equal(installEntryRel('linux-x64'), 'AGE-CN');
  const root = path.join(os.tmpdir(), 'gui-stage');
  assert.equal(
    installEntryPath(root, 'macos-arm64'),
    path.join(root, 'AmayuiCN.app', 'Contents', 'MacOS', 'AGE-CN'),
  );
  assert.equal(installEntryPath(root, 'win64'), path.join(root, 'AGE-CN.exe'));
  assert.equal(installEntryPath(root, 'linux-x64'), path.join(root, 'AGE-CN'));
});

test('★ e：默认落点 = dist/release（--out 只换根）', () => {
  assert.equal(DEFAULT_PACKAGE_OUT_DIR, path.join(REPO_ROOT, 'dist', 'release'));
  assert.equal(resolveOutDir({}), DEFAULT_PACKAGE_OUT_DIR);
  const ctx = loadContext({ platform: 'macos-arm64', out: path.join(os.tmpdir(), 'x'), external: false, probe: fakeProbe });
  assert.equal(ctx.outDir, path.resolve(path.join(os.tmpdir(), 'x')));
});

// ─────────────────────────────────────────────────────────── b / c / d：绿路径

test('★ b：同输入两次 build ⇒ zip 与 manifest 字节完全相同', () => {
  withFixture((f) => {
    assert.equal(build(f), 0, '绿路径必须 exit 0');
    const zip1 = fs.readFileSync(zipPath(f));
    const manPath = path.join(distRoot(f), 'resources', 'manifest.json');
    const man1 = fs.readFileSync(manPath);
    assert.equal(build(f), 0, '第二次也必须 exit 0');
    assert.ok(zip1.equals(fs.readFileSync(zipPath(f))), 'zip 必须同输入同字节');
    assert.ok(man1.equals(fs.readFileSync(manPath)), 'manifest 必须同输入同字节（无 generatedAt）');
  });
});

test('★ c：manifest 的每条 rel/sha256/size 与暂存树一致；集合恰好是真源算出来的那些', () => {
  withFixture((f) => {
    assert.equal(build(f), 0);
    const root = distRoot(f);
    const doc = JSON.parse(fs.readFileSync(path.join(root, 'resources', 'manifest.json'), 'utf8'));
    assert.equal(doc.schema, 1);
    assert.equal(doc.product, 'AmayuiCN');
    assert.equal(doc.version, 'v9.9');
    assert.equal(doc.platform, 'macos-arm64');

    const want = [
      'fonts/Amayui-CN_cnjp-Bold.ttf',
      'fonts/Amayui-CN_cnjp.ttf',
      ...f.allBlocks.map((b) => `resources/${b}.AGF`),
      'resources/age/AGE.EXE',
      'resources/LOOSE.BIN',
    ];
    const got = doc.files.map((x) => x.rel);
    for (const rel of want) assert.ok(got.includes(rel), `manifest 漏了 ${rel}`);
    // ★ P0-2 形状：BIN/AGF **摊平在 bundle 根**（guest 根名 = 文件名），⛔ 没有 BIN/AGF 子目录。
    const binAgf = got.filter((r) => /\.(BIN|AGF)$/i.test(r));
    assert.equal(binAgf.length, f.allBlocks.length + 1, 'BIN 1 支 + AGF 全部');
    for (const rel of binAgf) {
      assert.match(rel, /^resources\/[^/]+\.(BIN|AGF)$/i, `BIN/AGF 必须在 resources/ 根：${rel}`);
      assert.ok(!rel.startsWith('resources/BIN/') && !rel.startsWith('resources/AGF/'), `不许有 resources/BIN|AGF 子目录：${rel}`);
    }
    assert.ok(!got.includes('AGERC.DLL'), 'AGERC.DLL 不 v1 bundle');
    assert.ok(!got.includes('resources/manifest.json'), 'manifest 不列自己');
    assert.ok(!got.some((r) => r.includes('.app/')), 'manifest 不列 .app 内件');
    assert.ok(!got.some((r) => r === 'AGE-CN'), 'manifest 不列 mac 可执行');
    assert.deepEqual(got, [...got].sort((a, b) => Buffer.compare(Buffer.from(a), Buffer.from(b))), 'files[] 按 rel 字节序');
    assert.ok(got.length >= want.length);

    for (const x of doc.files) {
      const buf = fs.readFileSync(path.join(root, ...x.rel.split('/')));
      assert.equal(buf.length, x.size, `${x.rel} 的 size`);
      assert.equal(sha256buf(buf), x.sha256, `${x.rel} 的 sha256`);
      assert.ok(!x.source.startsWith('/'), `source 不许以 / 开头：${x.source}`);
      assert.ok(!path.isAbsolute(x.source) && !/^[A-Za-z]:[\\/]/.test(x.source), `source 必须是仓库相对路径：${x.source}`);
      assert.ok(!x.source.includes(f.root), 'source 不许带本机绝对路径');
      if (os.hostname()) assert.ok(!x.source.includes(os.hostname()), 'source 不许带主机名');
      assert.ok(!x.source.includes('\\'), 'source 用 POSIX 分隔');
    }
  });
});

test('★ d：mac zip 整棵复制 install tree 的 .app（Info.plist / AppIcon / core dylib / _CodeSignature 原样）', () => {
  withFixture((f) => {
    assert.equal(build(f), 0);
    const entries = readZipEntries(fs.readFileSync(zipPath(f)));
    const execRel = `${distName()}/AmayuiCN.app/Contents/MacOS/AGE-CN`;
    const exec = entries.find((e) => e.name === execRel);
    assert.ok(exec, 'zip 里必须有 Contents/MacOS/AGE-CN');
    // ★ 字面量判据（P1-1）：期望值**不许**从 MAC_EXEC_MODE / FILE_MODE 抄（常量自指 ⇒ 改坏常量仍绿）
    assert.equal(exec.mode, 0o755, '主可执行必须是 0755');
    assert.equal(exec.madeByOs, 3, 'version made by 的 OS 必须是 Unix（3）');
    for (const e of entries) {
      assert.equal(e.madeByOs, 3);
      if (e.name === execRel) continue;
      assert.equal(e.mode, 0o644, `${e.name} 应当是 0644`);
    }

    // ★ 整棵复制：install tree 里的这些文件必须**逐字节**进 zip（package ⛔ 不重写、⛔ 不重签）
    const copied = [
      'AmayuiCN.app/Contents/Info.plist',
      'AmayuiCN.app/Contents/Resources/AppIcon.icns',
      'AmayuiCN.app/Contents/Resources/install-tree.txt',
      'AmayuiCN.app/Contents/MacOS/libemulator-lift-aot-core.dylib',
      'AmayuiCN.app/Contents/_CodeSignature/CodeResources',
    ];
    for (const rel of copied) {
      const got = entries.find((e) => e.name === `${distName()}/${rel}`);
      assert.ok(got, `zip 必须含 ${rel}`);
      assert.ok(
        got.data.equals(fs.readFileSync(path.join(f.install, ...rel.split('/')))),
        `${rel} 必须与 install tree 逐字节相同`,
      );
    }
    // ★ 签名与 Info.plist 都是 CMake install 的那一份：package 不再生成 plist / 图标
    const plist = entries.find((e) => e.name === `${distName()}/AmayuiCN.app/Contents/Info.plist`);
    assert.ok(plist.data.toString('utf8').includes('install-tree'), 'Info.plist 必须来自 install tree（不是 package 生成）');
  });
});

test('★ mac 完整 app 树：缺 core dylib / Info.plist ⇒ 红；@rpath 该 dylib 合法，其它非系统 dylib 仍红', () => {
  withFixture((f) => {
    const coreDep = () => ({ ...fakeProbe(), deps: ['@rpath/libemulator-lift-aot-core.dylib', '/usr/lib/libSystem.B.dylib'] });
    assert.equal(planPackage(ctxFor(f, { probe: coreDep })).ok, true, '同目录 core dylib 存在时 @rpath 依赖合法');

    // 缺 core dylib ⇒ 红
    fs.rmSync(f.coreDylib);
    const noCore = planPackage(ctxFor(f, { probe: coreDep }));
    assert.equal(noCore.ok, false);
    assert.ok(noCore.problems.some((p) => /libemulator-lift-aot-core\.dylib/.test(p)), noCore.problems.join('; '));
    writeInstallApp(f); // 复原

    // 缺 Info.plist（install tree 不完整）⇒ 红
    fs.rmSync(path.join(f.install, 'AmayuiCN.app', 'Contents', 'Info.plist'));
    const noPlist = planPackage(ctxFor(f));
    assert.equal(noPlist.ok, false);
    assert.ok(noPlist.problems.some((p) => /Info\.plist/.test(p)), noPlist.problems.join('; '));
    writeInstallApp(f);

    // 其它非系统 dylib 仍红
    const badDep = () => ({ ...fakeProbe(), deps: ['/opt/homebrew/lib/libfoo.dylib'] });
    const bad = planPackage(ctxFor(f, { probe: badDep }));
    assert.equal(bad.ok, false);
    assert.ok(bad.problems.some((p) => /非系统依赖 \/opt\/homebrew\/lib\/libfoo\.dylib/.test(p)), bad.problems.join('; '));
  });
});

test('★ 签名归 package：defer 到最终 .app 且只调一次 codesign --deep', () => {
  const d = describe();
  assert.ok(d.externalCommands.includes('codesign'), 'package 必须在最终 app 上做 ad-hoc 签名');
  assert.ok(
    d.invariants.some((i) => /codesign --force --deep --sign -/.test(i.text) && /一次/.test(i.text)),
    '不变量必须写明 package 对最终 .app 做一次 --deep 签名',
  );
  withFixture((f) => {
    // external:false 是纯测试注入：不跑 codesign，夹具的 _CodeSignature 原样保留。
    assert.equal(build(f), 0);
    const entries = readZipEntries(fs.readFileSync(zipPath(f)));
    const sig = entries.find((e) => e.name === `${distName()}/AmayuiCN.app/Contents/_CodeSignature/CodeResources`);
    assert.ok(sig);
    assert.equal(sig.data.toString('utf8'), INSTALL_SIGNATURE);
  });
});

// ─────────────────────────────────────────────────────────── C1b：随包插件

test('★ C1b：入口 + settings.ts + lib/** + index.json 进 products/manifest；index sha == 入口字节', () => {
  withFixture((f) => {
    assert.equal(build(f), 0, '含随包插件的绿路径必须 exit 0');
    const root = distRoot(f);
    const index = JSON.parse(fs.readFileSync(path.join(root, 'resources', 'plugins', 'index.json'), 'utf8'));
    assert.equal(index.schema, 1);

    const plan = planPackage(ctxFor(f));
    assert.equal(plan.ok, true, plan.problems.join('; '));
    const rels = new Set(plan.products.map((p) => p.rel));
    assert.ok(rels.has('resources/plugins/index.json'), 'index.json 必须进 products');
    assert.ok(rels.has('resources/plugins/settings.ts'), '共享 settings.ts 必须进 products');
    assert.ok([...rels].some((r) => r.startsWith('resources/plugins/lib/')), 'lib/** 必须进 products');

    // ★ 不断言"当前有几个插件"：清单里的**每一条**都必须被复制，且 sha 与入口字节一致。
    for (const p of index.plugins) {
      const buf = fs.readFileSync(path.join(root, ...p.entry.split('/')));
      assert.equal(sha256buf(buf), p.sha256, `${p.id} 的 index sha256 必须等于入口字节`);
      assert.ok(rels.has(p.entry), `${p.entry} 必须在 products 里`);
    }

    const man = JSON.parse(fs.readFileSync(path.join(root, 'resources', 'manifest.json'), 'utf8'));
    assert.ok(man.files.some((x) => x.rel === 'resources/plugins/index.json'), 'manifest 必须列 index.json');
    for (const p of index.plugins) {
      assert.ok(man.files.some((x) => x.rel === p.entry), `manifest 必须列 ${p.entry}`);
    }
    assert.deepEqual(fs.readdirSync(path.join(root, 'resources', 'plugins', 'lib')).sort(), ['helper.ts', 'nested']);
  });
});

test('★ C1b：allowlist 入口缺件 ⇒ 计划报错、exit 1、一个文件都不落', () => {
  withFixture((f) => {
    fs.rmSync(path.join(f.app, 'scripts', 'plugins', 'demo-plugin.ts'));
    const plan = planPackage(ctxFor(f));
    assert.equal(plan.ok, false);
    assert.ok(plan.problems.some((p) => /entry 的源文件不在/.test(p)), plan.problems.join('; '));
    assert.equal(build(f), 1);
    assert.ok(outIsEmpty(f), '插件 allowlist 缺件时一个文件都不许落');
  });
});

// ─────────────────────────────────────────────────────────── i：不碰别人的落点

test('★ i：只写 --out 根，不碰 dist/install / dist/patch', () => {
  withFixture((f) => {
    const install = path.join(f.root, 'dist', 'install');
    const patch = path.join(f.root, 'dist', 'patch');
    fs.mkdirSync(install, { recursive: true });
    fs.mkdirSync(patch, { recursive: true });
    fs.writeFileSync(path.join(install, 'marker.txt'), 'install 不该被动');
    fs.writeFileSync(path.join(patch, 'marker.txt'), 'patch 不该被动');
    const beforeInstall = fs.readdirSync(install).sort();
    const beforePatch = fs.readdirSync(patch).sort();
    const beforeText = fs.readFileSync(path.join(f.releaseDir, 'amayui.json'));

    assert.equal(build(f), 0);
    assert.deepEqual(fs.readdirSync(install).sort(), beforeInstall);
    assert.deepEqual(fs.readdirSync(patch).sort(), beforePatch);
    assert.equal(fs.readFileSync(path.join(install, 'marker.txt'), 'utf8'), 'install 不该被动');
    assert.equal(fs.readFileSync(path.join(patch, 'marker.txt'), 'utf8'), 'patch 不该被动');
    assert.ok(beforeText.equals(fs.readFileSync(path.join(f.releaseDir, 'amayui.json'))), '真源只读');
    assert.deepEqual(fs.readdirSync(f.out), ['v9.9'], '只写版本目录');
  });
});

// ─────────────────────────────────────────────────────────── 附加：JSON / 纯工具

test('--json：plan 输出 problems / warnings（失败也机器可读）', () => {
  withFixture((f) => {
    fs.rmSync(f.macExe);
    const { code, out } = capture(() => packageMain([...argsFor(f).filter((a) => a !== '--build'), '--plan', '--json'], { probe: fakeProbe, external: false }));
    assert.equal(code, 1);
    const j = JSON.parse(out);
    assert.equal(j.ok, false);
    assert.ok(Array.isArray(j.problems) && j.problems.some((p) => /缺发行入口/.test(p)));
    assert.ok(Array.isArray(j.warnings));
    assert.equal(j.platform, 'macos-arm64');
  });
});

test('zip 的 unix 模式是 additve：缺省仍是 FAT / 0644；readZipEntries 能读模式', () => {
  const data = Buffer.from('x');
  const plain = buildZip([{ name: 'a', data }]);
  assert.equal(readZipEntries(plain)[0].madeByOs, 0);
  assert.equal(readZipEntries(plain)[0].mode, 0o644);
  const unixZip = buildZip([{ name: 'a', data, mode: 0o755 }], { unix: true });
  const e = readZipEntries(unixZip)[0];
  assert.equal(e.madeByOs, 3);
  assert.equal(e.mode, 0o755);
  assert.equal(e.fileType, 0o100000);
});

test('icns：只从 .ico 的 DIB 生成有真源的尺寸（不放大到 512/1024）', () => {
  const built = buildIcns(makeIco());
  assert.deepEqual(built.problems, []);
  assert.deepEqual(built.types, ['ic08', 'ic13', 'ic07', 'ic12', 'ic11']);
  const back = readIcns(built.buf);
  assert.deepEqual(back.problems, []);
  assert.deepEqual(back.types.map((t) => t.type), built.types);

  // ★ PNG 载荷的真实 IHDR 尺寸（P1-1：只断言 type 名单会漏掉"ic07 塞 256 的 PNG"）
  const dimsOf = new Map();
  for (let off = 8; off + 8 <= built.buf.length; ) {
    const type = built.buf.subarray(off, off + 4).toString('latin1');
    const len = built.buf.readUInt32BE(off + 4);
    assert.ok(len >= 8 && off + len <= built.buf.length, `${type} 条目长度越界`);
    const payload = built.buf.subarray(off + 8, off + len);
    assert.equal(payload.subarray(0, 8).toString('hex'), '89504e470d0a1a0a', `${type} 的载荷必须是 PNG`);
    dimsOf.set(type, [payload.readUInt32BE(16), payload.readUInt32BE(20)]);
    off += len;
  }
  assert.deepEqual(dimsOf.get('ic08'), [256, 256]);
  assert.deepEqual(dimsOf.get('ic13'), [256, 256]);
  assert.deepEqual(dimsOf.get('ic07'), [128, 128]);
  assert.deepEqual(dimsOf.get('ic12'), [64, 64]);
  assert.deepEqual(dimsOf.get('ic11'), [32, 32]);
  const all = [...dimsOf.values()].map(([w, h]) => `${w}x${h}`);
  for (const want of ['256x256', '128x128', '64x64', '32x32']) assert.ok(all.includes(want), `必须包含 ${want}`);
  assert.ok(!all.some((s) => /^(512|1024)x/.test(s)), '源图只有 256 ⇒ 不许出现 512/1024');
});

test('summarizePlan 不含 Buffer（--json 可序列化）', () => {
  withFixture((f) => {
    const plan = planPackage(loadContext({
      platform: 'macos-arm64', buildDir: f.build, installRoot: f.install, appDir: f.app, out: f.out, patch: f.patch,
      agfDir: f.agfDir, agerc: f.agerc, fonts: f.fonts, age: f.age, releaseDir: f.releaseDir,
      base: f.base, external: false, probe: fakeProbe,
    }));
    assert.equal(plan.ok, true, plan.problems.join('; '));
    const s = summarizePlan(plan);
    assert.doesNotThrow(() => JSON.stringify(s));
    assert.ok(s.products.length > 0);
    assert.equal(s.products.some((p) => p.buf), false);
  });
});
