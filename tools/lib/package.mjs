/**
 * tools/lib/package.mjs — **发行打包的领域模型**（GUI 发行入口 → mac `.app` / win zip）
 *
 * 与 `tools/lib/release.mjs` 的边界（设计真源：`docs/03-emulator/release-packaging.md` §6）：
 *   · `release` = 翻译补丁包（`dist/patch/`）与测试安装树（`dist/install/`），核心不变量是**译文完整性**；
 *   · `package` = **可执行产物**（mac `.app` / win zip），核心不变量是**链接闭包 + 包形状 + 签名 + 清单**。
 * 两者**共用** `collectChanged()`（BIN 的 resultSha 复核）与 `distributionFonts()`，⛔ 不另存同步清单。
 *
 * ## 唯一的写入口
 * `planPackage()` 只读（算完所有问题再决定要不要写）；`writePackage()` 是唯一写路径：
 * 先写**暂存树** → 回读复验 → 全平台都绿才 `rename` 到 `dist/release/<ver>/`。失败整棵撤掉。
 * ⛔ 不构建、不调用 cmake/ninja/ctest/release pack；只读 `out/`。
 *
 * ## 外部命令（只读；失败必须报出来）
 * `ditto`（mac zip 解压复验）· `otool`（Mach-O 探针）。
 * ★ mac 的 ad-hoc 签名由**本 package 脚本**在最终分发树复制完成后对 `.app` 做一次
 *   `codesign --force --deep --sign -`（CMake install tree 本身不签名）。
 * 纯测试用 `probe` + `external:false` 注入，不跑任何外部命令。
 */
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { runCapture } from './exec.mjs';
import { sha256buf } from './fsx.mjs';
import { peImageBase, peMap } from './ledger.mjs';
import { loadManifest } from './manifest.mjs';
import { DEFAULT_MANIFEST, REPO_ROOT } from './paths.mjs';
import { DEFAULT_PATCH, DEFAULT_SUBS } from './patch.mjs';
import {
  DEFAULT_AGF_DIR,
  DEFAULT_AGERC,
  DEFAULT_FONTS_DIR,
  DEFAULT_RELEASE_DIR,
  changelogVersion,
  collectChanged,
  distributionFonts,
  loadContext as loadReleaseContext,
  relToRepo,
} from './release.mjs';
import { buildZip, readZipEntries } from './zip.mjs';

// ─────────────────────────────────────────────────────────── 口径与落点

export const PRODUCT = 'AmayuiCN';
/** 本地默认产物根（用户新口径；设计稿的 `dist/emulator/<ver>` 已被它覆盖） */
export const DEFAULT_PACKAGE_OUT_DIR = path.join(REPO_ROOT, 'dist', 'release');
export const DEFAULT_BUILD_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift', 'out');
/** 插件 allowlist 里的 `entry` 相对**这个根**（`apps/emulator-lift/scripts/plugins/…`）。 */
export const DEFAULT_APP_DIR = path.join(REPO_ROOT, 'apps', 'emulator-lift');
export const DEFAULT_AGE = path.join(REPO_ROOT, 'corpus', 'assets', 'age', 'AGE.EXE__dumped.sectfix.EXE');

export const PLATFORMS = ['macos-arm64', 'win64'];
export const APP_NAME = 'AmayuiCN.app';
export const MAC_EXEC_NAME = 'AGE-CN';
export const WIN_EXEC_NAME = 'AGE-CN.exe';
/** zip 里的 POSIX 模式**来自固定表**，⛔ 不来自 `fs.stat().mode`（umask / 平台会让字节漂） */
export const MAC_EXEC_MODE = 0o755;
export const FILE_MODE = 0o644;
/**
 * CMake install 产出的 Info.plist 固定 12.0；package 不再写 plist，只用这个下限核对二进制 minos
 * （> 12.0 只 warn，提示用 `CMAKE_OSX_DEPLOYMENT_TARGET=12.0` 重建）。
 */
export const LS_MINIMUM_SYSTEM_VERSION = '12.0';

export const AGE_DEST = 'resources/age/AGE.EXE';
// ★ 父级裁决（2026-12-03，P0-2）：BIN / AGF **摊平到 bundle 根** —— 运行期 VFS bundle 层把 guest 根
//   直接映射到 `<distRoot>/resources/`（`aot_app.cpp` 的 `bundle_dir = resources`，`vfs.cpp` 逐段
//   `lookupSegment` 到 bundle 根，**没有 BIN/AGF 前缀映射**）。引擎请求的是 guest 根名
//   （`$1$SCINIT.BIN` / `MI040.AGF`），所以包内必须就在 `resources/` 根；放进 `resources/BIN|AGF`
//   会让清单校验全绿、运行期却回落安装树 / ALF 的日文原件（静默不生效）。
export const BIN_DEST = 'resources';
export const AGF_DEST = 'resources';
export const FONT_DEST = 'fonts';
export const MANIFEST_DEST = 'resources/manifest.json';
/** 随包插件：入口 + 共享 `settings.ts` + `lib/**` 都摊在 `resources/plugins/` 下。 */
export const PLUGIN_DEST = 'resources/plugins';
export const PLUGIN_INDEX_DEST = 'resources/plugins/index.json';
const PLUGIN_ID_RE = /^[A-Za-z0-9_-]{1,64}$/;
const PLUGIN_CONFIG_ID_RE = /^[A-Za-z0-9._-]{1,64}$/;

/** 随包文本：真源在 `release/`，包内改名（不改现有补丁包的 `安装说明.md`） */
export const PRODUCT_TEXTS = [
  { src: 'amayui.json', dest: 'amayui.json' },
  { src: '安装说明-模拟器.md', dest: '安装说明.md' },
  { src: 'CHANGELOG.md', dest: 'CHANGELOG.md' },
];

/**
 * 发行入口 = **CMake install tree** 里的确定路径（`emulator-lift-gui-stage` 的产物）。
 * ⛔ 不在构建树里找 GUI 二进制、⛔ 没有 `--exe` 逃生口：缺入口就是 exit 1。
 * mac 的 core dylib 与 `AGE-CN` 同在 `Contents/MacOS/`，随 `.app` 一起复制进 zip。
 */
export const CORE_DYLIB_NAME = 'libemulator-lift-aot-core.dylib';
export const MAC_APP_MACOS_REL = `${APP_NAME}/Contents/MacOS`;
export const MAC_CORE_DYLIB_REL = `${MAC_APP_MACOS_REL}/${CORE_DYLIB_NAME}`;

/** install root 下的入口相对路径（POSIX 分隔）；linux 不产包，但路径规则保持一致 */
export function installEntryRel(platform) {
  if (platform === 'macos-arm64') return `${MAC_APP_MACOS_REL}/${MAC_EXEC_NAME}`;
  if (platform === 'win64') return WIN_EXEC_NAME;
  return MAC_EXEC_NAME;
}

/** 按平台拼出的**唯一**发行入口绝对路径 */
export function installEntryPath(installRoot, platform) {
  return path.join(installRoot, ...installEntryRel(platform).split('/'));
}

const SYSTEM_DLLS = new Set([
  'kernel32', 'kernelbase', 'user32', 'gdi32', 'gdiplus', 'advapi32', 'ole32', 'oleaut32', 'shell32', 'shlwapi',
  'comctl32', 'comdlg32', 'winmm', 'version', 'imm32', 'win32u', 'd3d9', 'd3d10', 'd3d10_1', 'd3d10level9',
  'd3d11', 'd3d12', 'dxgi', 'dxcore', 'd3dcompiler_47', 'dsound', 'ksuser', 'msacm32', 'setupapi', 'cfgmgr32',
  'powrprof', 'bcrypt', 'crypt32', 'cryptbase', 'ncrypt', 'wintrust', 'imagehlp', 'ntdll', 'secur32', 'sechost',
  'iphlpapi', 'mswsock', 'ws2_32', 'wsock32', 'dbghelp', 'psapi', 'xinput1_4', 'hid', 'dinput8', 'wldap32', 'uxtheme',
  'dwmapi', 'dwrite', 'd2d1', 'mf', 'mfplat', 'mfuuid', 'mfreadwrite', 'mfcore', 'avrt', 'winhttp', 'wininet',
  'urlmon', 'winspool', 'userenv', 'mpr', 'netapi32', 'rpcrt4', 'combase', 'clbcatq', 'wtsapi32', 'dnsapi',
  'normaliz', 'profapi', 'shcore', 'twinapi', 'dcomp', 'oleacc', 'uiautomationcore', 'msimg32', 'opengl32',
  'glu32', 'msvfw32', 'avifil32', 'ucrtbase', 'dxva2', 'evr', 'quartz', 'propsys', 'windowscodecs', 'wldap32',
]);
// ★ VC 运行库按**前缀族**判（P2-3）：新版 VS 会导入 `msvcp140_atomic_wait` / `vcruntime140_1` 这类
//   带后缀的件；它们都属"玩家装 vc_redist、不随包"那一档，⛔ 不当成"缺 DLL"硬红。
const RUNTIME_DLL_PREFIXES = ['vcruntime140', 'msvcp140', 'concrt140', 'vcomp140', 'mfc140'];
const isRuntimeDll = (base) => RUNTIME_DLL_PREFIXES.some((p) => base.startsWith(p));

const posix = (p) => p.split(path.sep).join('/');
const byteCompare = (a, b) => Buffer.compare(Buffer.from(a, 'utf8'), Buffer.from(b, 'utf8'));

/**
 * manifest 的 `source`：**仓库相对路径**。
 * 正常打包时来源都在仓内，`relToRepo()` 就是答案；夹具 / 诊断用 `--fonts` 等把根指到仓外时，
 * 退回该件的**规范真源标识**（⛔ 绝不写绝对路径 / 主机名）。
 */
function sourceRel(file, canonical) {
  const rel = relToRepo(file);
  return path.isAbsolute(rel) ? canonical : rel;
}

/** 点分版本比较（`26.0` > `12.0`）；只用于 warning，不追求 semver 语义 */
function compareVersions(a, b) {
  const pa = String(a).split('.').map((n) => Number.parseInt(n, 10) || 0);
  const pb = String(b).split('.').map((n) => Number.parseInt(n, 10) || 0);
  for (let i = 0; i < Math.max(pa.length, pb.length); i += 1) {
    const d = (pa[i] ?? 0) - (pb[i] ?? 0);
    if (d) return d;
  }
  return 0;
}

/** 宿主平台（只产宿主；`all` 必须显式） */
export function hostPlatform() {
  if (process.platform === 'darwin' && process.arch === 'arm64') return 'macos-arm64';
  if (process.platform === 'win32' && process.arch === 'x64') return 'win64';
  return null;
}

export function resolveOutDir(opts = {}) {
  return path.resolve(opts.out ?? DEFAULT_PACKAGE_OUT_DIR);
}

/** `undefined` = 宿主；`all` = 两平台（原子）；其余必须显式写在 PLATFORMS 里 */
export function resolvePlatform(platform) {
  if (platform === undefined || platform === null || platform === '') return hostPlatform();
  if (platform === 'all') return 'all';
  if (!PLATFORMS.includes(platform)) throw new Error(`--platform 只能是 ${PLATFORMS.join(' / ')} / all（实际：${platform}）`);
  return platform;
}

// ─────────────────────────────────────────────────────────── 上下文

/**
 * 把所有根收敛成一份上下文（测试可以注入 `probe` / `external:false`，不依赖 otool / ditto）。
 * @param {object} [opts]
 */
export function loadContext(opts = {}) {
  let platform = null;
  let usageError = null;
  try {
    platform = resolvePlatform(opts.platform);
  } catch (err) {
    usageError = err.message;
  }
  if (!platform && !usageError) {
    usageError = `本机平台（${process.platform}/${process.arch}）不是已知发行目标；请显式 --platform ${PLATFORMS.join(' / ')}`;
  }
  const buildDir = path.resolve(opts.buildDir ?? DEFAULT_BUILD_DIR);
  // ★ 发行入口的**唯一**来源：CMake install tree（`emulator-lift-gui-stage` ⇒
  //   `cmake --install <build> --prefix <build>/gui-stage --component gui`）。
  //   `--build-dir` 仍保留：`aot/lift_pin.h`、win RC、vcpkg DLL 闭包都从构建树读。
  const installRoot = path.resolve(opts.installRoot ?? path.join(buildDir, 'gui-stage'));
  return {
    usageError,
    platform,
    buildDir,
    installRoot,
    appDir: path.resolve(opts.appDir ?? DEFAULT_APP_DIR),
    outDir: resolveOutDir(opts),
    patchPath: path.resolve(opts.patch ?? DEFAULT_PATCH),
    subsPath: path.resolve(opts.subs ?? DEFAULT_SUBS),
    baseDir: opts.base ? path.resolve(opts.base) : null,
    manifest: opts.manifest ? path.resolve(opts.manifest) : DEFAULT_MANIFEST,
    agfDir: path.resolve(opts.agfDir ?? DEFAULT_AGF_DIR),
    agerc: path.resolve(opts.agerc ?? DEFAULT_AGERC),
    fontsDir: path.resolve(opts.fonts ?? DEFAULT_FONTS_DIR),
    agePath: path.resolve(opts.age ?? DEFAULT_AGE),
    releaseDir: path.resolve(opts.releaseDir ?? DEFAULT_RELEASE_DIR),
    blocks: opts.blocks ?? null,
    versionOverride: opts.version ? String(opts.version) : null,
    external: opts.external !== false,
    probe: opts.probe ?? defaultProbe,
  };
}

// ─────────────────────────────────────────────────────────── 平台探针（只读）

/**
 * Mach-O 探针：`otool -l` 取 `LC_BUILD_VERSION.minos`，`otool -L` 取依赖。
 * ★ `LSMinimumSystemVersion` 由 CMake install 的 Info.plist 固定 12.0；这里读 minos 只用于 warning
 *   （`> 12.0` ⇒ 提示用 `CMAKE_OSX_DEPLOYMENT_TARGET=12.0` 重建）。package ⛔ 不写 plist。
 * @returns {{format:string, arch:string, minOs:string|null, deps:string[], problems:string[]}}
 */
export function probeMachO(file) {
  const problems = [];
  let buf;
  try {
    buf = fs.readFileSync(file);
  } catch (err) {
    return { format: 'missing', arch: '', minOs: null, deps: [], problems: [`读不到：${err.message}`] };
  }
  if (buf.length < 8) return { format: 'unknown', arch: '', minOs: null, deps: [], problems: ['不足 8 字节'] };
  const magic = buf.readUInt32LE(0);
  if (magic !== 0xfeedfacf && magic !== 0xfeedface) {
    return { format: 'unknown', arch: '', minOs: null, deps: [], problems: ['不是 Mach-O（magic 不符）'] };
  }
  const cputype = buf.readUInt32LE(4);
  const arch = cputype === 0x0100000c ? 'arm64' : cputype === 0x01000007 ? 'x64' : `cputype:${cputype}`;
  const l = runCapture(path.dirname(file), 'otool', ['-l', file]);
  if (l.error || l.code !== 0) {
    return { format: 'macho', arch, minOs: null, deps: [], problems: [`otool -l 失败：${l.error ?? `退出 ${l.code}`}`] };
  }
  const minos = /\bminos\s+(\d+\.\d+(?:\.\d+)?)/.exec(l.out);
  if (!minos) problems.push('otool -l 里找不到 LC_BUILD_VERSION.minos');
  const ld = runCapture(path.dirname(file), 'otool', ['-L', file]);
  if (ld.error || ld.code !== 0) problems.push(`otool -L 失败：${ld.error ?? `退出 ${ld.code}`}`);
  const deps = ld.out
    .split('\n')
    .map((s) => /^\s+(\S+)\s+\(compatibility version/.exec(s))
    .filter(Boolean)
    .map((m) => m[1]);
  return { format: 'macho', arch, minOs: minos ? minos[1] : null, deps, problems };
}

/** 读 PE 头 + 导入目录（RVA → 文件偏移走 `ledger.peMap` 的唯一一份节表解析） */
function readPeInfo(file) {
  const b = fs.readFileSync(file);
  const problems = [];
  if (b.length < 0x40 || b[0] !== 0x4d || b[1] !== 0x5a) {
    return { format: 'unknown', arch: '', imports: [], problems: ['不是 PE（缺 MZ）'] };
  }
  // e_lfanew 手算 4 字节（那两条"PE 节表"特征串只许出现在 ledger.mjs，见 ledger.test.mjs）
  const peAt = b[0x3c] | (b[0x3d] << 8) | (b[0x3e] << 16) | (b[0x3f] << 24);
  if (peAt + 24 > b.length || b[peAt] !== 0x50 || b[peAt + 1] !== 0x45 || b[peAt + 2] !== 0 || b[peAt + 3] !== 0) {
    return { format: 'unknown', arch: '', imports: [], problems: ['不是 PE（PE 签名不符）'] };
  }
  const machine = b.readUInt16LE(peAt + 4);
  const arch = machine === 0x8664 ? 'x64' : machine === 0x014c ? 'x86' : `machine:0x${machine.toString(16)}`;
  const opt = peAt + 24;
  const magic = b.readUInt16LE(opt);
  if (magic !== 0x20b) problems.push(`不是 PE32+（optional magic 0x${magic.toString(16)}）`);
  const imageBase = peImageBase(b, peAt);
  const offOfRva = (rva) => peMap(b, imageBase + rva)?.offset ?? -1;
  const cstr = (off) => {
    if (off < 0) return '';
    let e = off;
    while (e < b.length && b[e] !== 0) e += 1;
    return b.toString('latin1', off, e);
  };
  const dirOff = opt + (magic === 0x20b ? 112 : 96);
  const impRva = b.readUInt32LE(dirOff + 8);
  const imports = [];
  if (impRva) {
    let d = offOfRva(impRva);
    while (d > 0) {
      const oft = b.readUInt32LE(d);
      const nameRva = b.readUInt32LE(d + 12);
      const ft = b.readUInt32LE(d + 16);
      if (!oft && !nameRva && !ft) break;
      const module = cstr(offOfRva(nameRva));
      if (module) imports.push({ module });
      const t = offOfRva(oft || ft);
      if (t < 0) break;
      d += 20;
    }
  }
  return { format: 'pe', arch, imports, problems };
}

/** CLI 缺省探针：按扩展名 / magic 选 Mach-O 或 PE */
export function defaultProbe(file) {
  let buf;
  try {
    buf = fs.readFileSync(file);
  } catch (err) {
    return { format: 'missing', arch: '', minOs: null, deps: [], imports: [], problems: [`读不到：${err.message}`] };
  }
  if (buf.length >= 2 && buf[0] === 0x4d && buf[1] === 0x5a) return readPeInfo(file);
  return probeMachO(file);
}

// ─────────────────────────────────────────────────────────── 小工具

const isLfsPointer = (buf) => /^version https:\/\/git-lfs\.github\.com\/spec\/v1/m.test(buf.subarray(0, 80).toString('latin1'));
const has = (buf, bytes, at = 0) => buf.length >= at + bytes.length && buf.subarray(at, at + bytes.length).equals(Buffer.from(bytes));

function readPinHeader(buildDir) {
  const p = path.join(buildDir, 'aot', 'lift_pin.h');
  if (!fs.existsSync(p)) return { sha: null, path: p, problem: `pin 头不在：${relToRepo(p)}（先构建 AOT 臂）` };
  const m = /#define\s+LIFT_AOT_PIN_SHA256\s+"([0-9a-f]{64})"/.exec(fs.readFileSync(p, 'utf8'));
  if (!m) return { sha: null, path: p, problem: `pin 头里没有 LIFT_AOT_PIN_SHA256：${relToRepo(p)}` };
  return { sha: m[1], path: p, problem: null };
}

function readReleaseTexts(ctx) {
  const problems = [];
  const texts = [];
  for (const t of PRODUCT_TEXTS) {
    const src = path.join(ctx.releaseDir, t.src);
    if (!fs.existsSync(src)) {
      problems.push(`随包文本不在：${relToRepo(src)}`);
      continue;
    }
    const buf = fs.readFileSync(src);
    texts.push({ ...t, buf, sha256: sha256buf(buf), source: relToRepo(src) });
  }
  return { texts, problems };
}

// ─────────────────────────────────────────────────────────── 随包插件（allowlist → resources/plugins）

/**
 * 读 `release/plugins.json`（发行 allowlist）并逐条校验：`id` / `entry` / 源文件缺件。
 * ★ `entry` 是**仓库源路径**，相对 `ctx.appDir`（`apps/emulator-lift/`）；打包后映射到
 *   `resources/plugins/<id>.<ext>`（保持 `settings.ts` / `lib/**` 的相对布局，入口 import 才成立）。
 * ★ 缺件 / 坏 id / entry 越界 ⇒ `problems`（调用方 exit 1，**一个文件都不落**）。
 * ⛔ 不读 `resources/plugins/` 目录：allowlist 是唯一枚举面。
 */
function readPluginAllowlist(ctx, problems) {
  const file = path.join(ctx.releaseDir, 'plugins.json');
  const rel = relToRepo(file);
  if (!fs.existsSync(file)) {
    problems.push(`插件 allowlist 不在：${rel}`);
    return null;
  }
  let doc;
  try {
    doc = JSON.parse(fs.readFileSync(file, 'utf8'));
  } catch (err) {
    problems.push(`${rel} 不是严格 JSON：${err.message}`);
    return null;
  }
  if (doc === null || typeof doc !== 'object' || Array.isArray(doc)) {
    problems.push(`${rel} 顶层必须是 JSON 对象（{…}）`);
    return null;
  }
  if (doc.schema !== 1) problems.push(`${rel}：schema 必须是整数 1（收到 ${JSON.stringify(doc.schema)}）`);
  if (!Array.isArray(doc.plugins)) {
    problems.push(`${rel}：plugins 必须是数组（可以是空数组）`);
    return null;
  }
  const allowedKeys = new Set(['id', 'name', 'entry']);
  const entries = [];
  const seen = new Set();
  for (let i = 0; i < doc.plugins.length; i += 1) {
    const item = doc.plugins[i];
    const where = `${rel}：plugins[${i}]`;
    if (item === null || typeof item !== 'object' || Array.isArray(item)) {
      problems.push(`${where} 期望对象 {id,name?,entry}`);
      continue;
    }
    for (const key of Object.keys(item)) {
      if (key.startsWith('_') || allowedKeys.has(key)) continue;
      problems.push(`${where}.${key} 未知字段（打包器对拼写硬错；运行期才忽略未知字段）`);
    }
    const id = item.id;
    if (typeof id !== 'string' || !PLUGIN_ID_RE.test(id)) {
      problems.push(`${where}.id 必须匹配 ^[A-Za-z0-9_-]{1,64}$（收到 ${JSON.stringify(id)}）`);
      continue;
    }
    if (id === 'hud') {
      problems.push(`${where}.id \`hud\` 是保留 id（不能随包）`);
      continue;
    }
    if (seen.has(id)) {
      problems.push(`${where}.id 重复：${id}`);
      continue;
    }
    seen.add(id);
    if (Object.hasOwn(item, 'name') && typeof item.name !== 'string') {
      problems.push(`${where}.name 期望字符串`);
    }
    const entry = item.entry;
    if (typeof entry !== 'string' || entry === '') {
      problems.push(`${where}.entry 必须是非空字符串`);
      continue;
    }
    if (entry.includes('\\')) {
      problems.push(`${where}.entry 必须用 POSIX 分隔符（\`/\`），不许反斜杠：${entry}`);
      continue;
    }
    if (path.posix.isAbsolute(entry) || /^[A-Za-z]:\//.test(entry)) {
      problems.push(`${where}.entry 必须是相对路径（不许绝对 / 盘符）：${entry}`);
      continue;
    }
    const sourcePrefix = 'scripts/plugins/';
    if (!entry.startsWith(sourcePrefix)) {
      problems.push(`${where}.entry 必须在 \`${sourcePrefix}\` 下：${entry}`);
      continue;
    }
    const rest = entry.slice(sourcePrefix.length);
    const ext = path.posix.extname(rest);
    const stem = path.posix.basename(rest, ext);
    if (rest.includes('/') || !['.ts', '.js', '.mts'].includes(ext) || stem !== id) {
      problems.push(`${where}.entry 必须是 \`${sourcePrefix}<id>.ts|js|mts\`（stem == id，不递归）：${entry}`);
      continue;
    }
    const src = path.join(ctx.appDir, ...entry.split('/'));
    if (!fs.existsSync(src) || !fs.statSync(src).isFile()) {
      problems.push(`${where}.entry 的源文件不在：${relToRepo(src)}`);
      continue;
    }
    entries.push({ id, name: typeof item.name === 'string' ? item.name : '', entry, ext, src });
  }
  return { file, rel, entries };
}

/**
 * 把 allowlist 的入口、共享 `settings.ts`、整个 `lib/**` 复制成 `resources/plugins/**` 的 products，
 * 并生成 `resources/plugins/index.json`（`sha256` = 入口字节；模块图完整性由 manifest 覆盖）。
 * ★ 全部作为 products 进 `resources/manifest.json`；`verifyManifest` 会逐条回读。
 */
function collectPluginProducts(ctx, allowlist, problems) {
  if (!allowlist) return { products: [], entries: [] };
  const byRel = new Map();
  const add = (src, destRel) => {
    if (byRel.has(destRel)) {
      problems.push(`包内插件条目重名：${destRel}（${byRel.get(destRel).source} / ${relToRepo(src)}）`);
      return;
    }
    const buf = fs.readFileSync(src);
    byRel.set(destRel, { rel: destRel, buf, sha256: sha256buf(buf), source: sourceRel(src, destRel) });
  };

  const indexEntries = [];
  for (const item of allowlist.entries) {
    const destRel = `${PLUGIN_DEST}/${item.id}${item.ext}`;
    add(item.src, destRel);
    const rec = byRel.get(destRel);
    if (!rec) continue;
    indexEntries.push({
      id: item.id,
      ...(item.name ? { name: item.name } : {}),
      entry: destRel,
      sha256: rec.sha256,
    });
  }

  // 共享 auto-dependency：入口 `import "./settings.ts"` 与 `import "./lib/…"` 必须成立。
  const settingsSrc = path.join(ctx.appDir, 'scripts', 'plugins', 'settings.ts');
  if (!fs.existsSync(settingsSrc) || !fs.statSync(settingsSrc).isFile()) {
    problems.push(`插件共享 settings.ts 不在：${relToRepo(settingsSrc)}`);
  } else {
    add(settingsSrc, `${PLUGIN_DEST}/settings.ts`);
  }
  const libSrc = path.join(ctx.appDir, 'scripts', 'plugins', 'lib');
  if (!fs.existsSync(libSrc) || !fs.statSync(libSrc).isDirectory()) {
    problems.push(`插件共享 lib/ 目录不在：${relToRepo(libSrc)}`);
  } else {
    for (const rel of listTree(libSrc)) add(path.join(libSrc, ...rel.split('/')), `${PLUGIN_DEST}/lib/${rel}`);
  }

  const indexDoc = { schema: 1, plugins: indexEntries };
  const indexBuf = Buffer.from(`${JSON.stringify(indexDoc, null, 2)}\n`, 'utf8');
  if (byRel.has(PLUGIN_INDEX_DEST)) problems.push(`包内插件条目重名：${PLUGIN_INDEX_DEST}`);
  else {
    byRel.set(PLUGIN_INDEX_DEST, {
      rel: PLUGIN_INDEX_DEST,
      buf: indexBuf,
      sha256: sha256buf(indexBuf),
      source: sourceRel(allowlist.file, `${PLUGIN_INDEX_DEST}#allowlist`),
    });
  }

  return { products: [...byRel.values()], entries: indexEntries };
}

/** `--describe` 的插件条数（走 allowlist 的**同一条校验**，取有效条目数；⛔ 不手写数字）。 */
function pluginAllowlistCount(releaseDir) {
  const problems = [];
  const allowlist = readPluginAllowlist({ releaseDir, appDir: DEFAULT_APP_DIR }, problems);
  return allowlist ? allowlist.entries.length : null;
}

/**
 * 校验随包 `amayui.json`：**镜像运行期严格载入器**
 * `apps/emulator-lift/src/aot/app_config_json.cpp:41-175`（P2-4，2026-12-03 复审）。
 *
 * 为什么不能只查"我们关心的几个键"：载入器对**未知键 / 值域**是硬错（GUI 启动即 exit 2），
 * 而打包侧若只做宽松检查，就可能把一份 GUI 当场拒绝的模板盖进包 —— 玩家双击无效、包本身却全绿。
 * 这里按载入器的同一张表校验：`_` 前缀键在**所有层级**忽略；`schema` 缺省 = 1、出现必须是整数 1；
 * 顶层只认 `schema/game_dir/exe/bundle_dir/appdata/present/audio/font`；`appdata.mode` v1 只接受
 * `custom`（`system` 未实现、`install` 发行版不支持 ⇒ 都是 problem）。
 */
function checkAmayuiJson(text, productRels) {
  const problems = [];
  const where = (key) => (key ? `${text.source}：${key}` : text.source);
  let doc;
  try {
    doc = JSON.parse(text.buf.toString('utf8'));
  } catch (err) {
    return { problems: [`${text.source} 不是严格 JSON：${err.message}`] };
  }
  if (doc === null || typeof doc !== 'object' || Array.isArray(doc)) {
    return { problems: [`${where('')} 顶层必须是 JSON 对象（{…}）`] };
  }
  const ignored = (key) => key.startsWith('_');
  const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);

  // schema：缺省 1（与载入器一致）；出现则必须是整数 1（bool / 1.0 / "1" 都不算）
  if (Object.hasOwn(doc, 'schema') && (!Number.isInteger(doc.schema) || doc.schema !== 1)) {
    problems.push(`${where('schema')} 必须是整数 1（收到 ${JSON.stringify(doc.schema)}）`);
  }

  for (const key of Object.keys(doc)) {
    if (ignored(key) || key === 'schema') continue;
    const v = doc[key];
    if (key === 'game_dir' || key === 'exe' || key === 'bundle_dir') {
      if (typeof v !== 'string') problems.push(`${where(key)} 期望字符串`);
      continue;
    }
    if (key === 'present') {
      if (typeof v !== 'string' || !['headless', 'window', 'auto'].includes(v)) {
        problems.push(`${where(key)} 只能是 headless / window / auto（收到 ${JSON.stringify(v)}）`);
      }
      continue;
    }
    if (key === 'appdata') {
      if (!isObject(v)) {
        problems.push(`${where(key)} 期望对象 {"mode":…,"path":…}`);
        continue;
      }
      let hasMode = false;
      for (const sub of Object.keys(v)) {
        if (ignored(sub)) continue;
        const sv = v[sub];
        if (sub === 'mode') {
          if (typeof sv !== 'string') problems.push(`${where('appdata.mode')} 期望字符串`);
          else if (sv !== 'custom') {
            // 载入器：system ⇒ "v1 尚未实现"；install ⇒ "发行版不支持"；其余 ⇒ 值域错
            problems.push(`${where('appdata.mode')} 只能是 custom（收到 ${JSON.stringify(sv)}；载入器对 system/install/未知值硬错）`);
          }
          hasMode = true;
        } else if (sub === 'path') {
          if (typeof sv !== 'string') problems.push(`${where('appdata.path')} 期望字符串`);
        } else {
          problems.push(`${where(`appdata.${sub}`)} 未知键（载入器会硬错）`);
        }
      }
      if (!hasMode) problems.push(`${where('appdata.mode')} 缺 mode（期望 custom）`);
      continue;
    }
    if (key === 'audio') {
      if (!isObject(v)) {
        problems.push(`${where(key)} 期望对象 {"mode":"off"|"sdl","sound":bool}`);
        continue;
      }
      let hasMode = false;
      for (const sub of Object.keys(v)) {
        if (ignored(sub)) continue;
        const sv = v[sub];
        if (sub === 'mode') {
          if (typeof sv !== 'string' || !['off', 'sdl'].includes(sv)) {
            problems.push(`${where('audio.mode')} 只能是 off / sdl（收到 ${JSON.stringify(sv)}）`);
          }
          hasMode = true;
        } else if (sub === 'sound') {
          if (typeof sv !== 'boolean') problems.push(`${where('audio.sound')} 期望布尔 true / false`);
        } else {
          problems.push(`${where(`audio.${sub}`)} 未知键（载入器会硬错）`);
        }
      }
      if (!hasMode) problems.push(`${where('audio.mode')} 缺 mode（期望 off / sdl）`);
      continue;
    }
    if (key === 'font') {
      if (!isObject(v)) {
        problems.push(`${where(key)} 期望对象 {"face":…}`);
        continue;
      }
      for (const sub of Object.keys(v)) {
        if (ignored(sub)) continue;
        if (sub !== 'face') problems.push(`${where(`font.${sub}`)} 未知键（载入器会硬错）`);
        else if (typeof v[sub] !== 'string') problems.push(`${where('font.face')} 期望字符串`);
      }
      continue;
    }
    if (key === 'plugins') {
      // 镜像运行期严格载入器：只认 disabled / user_enabled；值必须是字符串数组，元素形状
      // `^[A-Za-z0-9._-]{1,64}$`（`_` 前缀子键忽略）。
      if (!isObject(v)) {
        problems.push(`${where(key)} 期望对象 {"disabled":[…],"user_enabled":[…]}`);
        continue;
      }
      for (const sub of Object.keys(v)) {
        if (ignored(sub)) continue;
        if (sub !== 'disabled' && sub !== 'user_enabled') {
          problems.push(`${where(`plugins.${sub}`)} 未知键（载入器会硬错）`);
          continue;
        }
        const arr = v[sub];
        if (!Array.isArray(arr)) {
          problems.push(`${where(`plugins.${sub}`)} 期望字符串数组`);
          continue;
        }
        for (let i = 0; i < arr.length; i += 1) {
          if (typeof arr[i] !== 'string' || !PLUGIN_CONFIG_ID_RE.test(arr[i])) {
            problems.push(
              `${where(`plugins.${sub}`)} 第 ${i} 项必须匹配 ^[A-Za-z0-9._-]{1,64}$（收到 ${JSON.stringify(arr[i])}）`,
            );
          }
        }
      }
      continue;
    }
    problems.push(`${where(key)} 未知键（载入器会硬错）`);
  }

  // 包内引用：exe / font.face 必须是**非空、相对、且真在包里**的路径
  for (const key of ['exe', 'font.face']) {
    const rel = key === 'exe' ? doc?.exe : doc?.font?.face;
    if (rel === undefined) continue; // 载入器允许缺省（引擎按缺省值解析）；这里只校验**写了**的引用
    if (typeof rel !== 'string' || rel === '') {
      problems.push(`${where(key)} 必须是非空相对路径`);
      continue;
    }
    if (path.isAbsolute(rel) || /^[A-Za-z]:[\\/]/.test(rel)) problems.push(`${where(key)} 必须是相对路径（实际 ${rel}）`);
    else if (!productRels.has(posix(rel))) problems.push(`${where(key)} 指向的文件不在包里（${rel}）`);
  }
  return { problems, doc };
}

/** 把产品条目排成 manifest 的 files[]（按 rel 的**字节序**） */
function manifestFiles(products) {
  return products
    .map((p) => ({ rel: p.rel, sha256: p.sha256, size: p.buf.length, source: p.source }))
    .sort((a, b) => byteCompare(a.rel, b.rel));
}

/** manifest：schema 1 · 无时间戳 / 主机名 / 绝对路径 */
export function buildManifest({ version, platform, products }) {
  return {
    schema: 1,
    product: PRODUCT,
    version,
    platform,
    files: manifestFiles(products),
  };
}

const manifestBufOf = (m) => Buffer.from(`${JSON.stringify(m, null, 2)}\n`, 'utf8');

// ─────────────────────────────────────────────────────────── 计划（只读）

/**
 * 算出完整计划：版本 / 条目 / manifest / `.app` / win 闭包 / 全部问题与警告。
 * **不写任何文件**；有 problems 时调用方仍可打印它们。
 */
export function planPackage(ctx) {
  const problems = [];
  const warnings = [];
  if (ctx.usageError) return { ok: false, problems: [ctx.usageError], warnings, usage: true, entries: [], products: [] };

  const platforms = ctx.platform === 'all' ? [...PLATFORMS] : [ctx.platform];

  // ── 版本：唯一真源 = release/CHANGELOG.md 第一节 ──
  const changelogPath = path.join(ctx.releaseDir, 'CHANGELOG.md');
  let versionInfo = null;
  if (!fs.existsSync(changelogPath)) {
    problems.push(`CHANGELOG 不在：${relToRepo(changelogPath)}`);
  } else {
    versionInfo = changelogVersion(fs.readFileSync(changelogPath, 'utf8'));
    if (!versionInfo) problems.push('release/CHANGELOG.md 里找不到版本节（规格：`## vX.Y（开发中）` 或 `## vX.Y（YYYY-MM-DD）`）');
    else if (!versionInfo.zipName) problems.push(`release/CHANGELOG.md 的版本节形态不合规格：\`## ${versionInfo.version}（${versionInfo.mark}）\``);
  }
  const effectiveVersion = ctx.versionOverride ?? versionInfo?.version ?? null;
  if (ctx.versionOverride && versionInfo && ctx.versionOverride !== versionInfo.version) {
    warnings.push(`--version ${ctx.versionOverride} 与 CHANGELOG 的 ${versionInfo.version} 不一致（只用于诊断 / 夹具）`);
  }
  const versionStem = ctx.versionOverride
    ? `${ctx.versionOverride}${versionInfo?.dev ? '-dev' : ''}`
    : versionInfo?.zipName?.replace(/\.zip$/i, '') ?? null;
  if (!effectiveVersion || !versionStem) problems.push('算不出版本 ⇒ 不知道目录 / zip 叫什么');

  // ── 翻译件 / 字体 / 变更集：**复用 release 的模型**（⛔ 不从 dist/install 读） ──
  let changed = { bins: [], agfs: [], problems: [], warnings: [], stats: { bins: 0, agfs: 0 } };
  let fonts = { fonts: [], problems: [] };
  try {
    const rctx = loadReleaseContext({
      // ★ release 的 loadContext 收的是**已载入的清单对象**（不是路径）；不给就让它读缺省清单。
      manifest: ctx.manifest ? loadManifest(ctx.manifest) : undefined,
      base: ctx.baseDir ?? undefined,
      patch: ctx.patchPath,
      subs: ctx.subsPath,
      agfDir: ctx.agfDir,
      blocks: ctx.blocks,
      agerc: ctx.agerc,
      fonts: ctx.fontsDir,
      releaseDir: ctx.releaseDir,
    });
    // ★ AGERC 不随包（v1 版本耦合，见 release-packaging.md §5）⇒ 不让它的缺件阻塞出包。
    //   `release` 仍用 includeAgerc 缺省 true（行为不变）。
    changed = collectChanged(rctx, { includeAgerc: false });
    fonts = distributionFonts(rctx);
  } catch (err) {
    problems.push(`变更集算不出来：${err.message}`);
  }
  problems.push(...changed.problems, ...fonts.problems);
  warnings.push(...changed.warnings);

  // ── AGE.EXE：sha 必须 == out/aot/lift_pin.h 的 pin ──
  let age = null;
  const pin = readPinHeader(ctx.buildDir);
  if (pin.problem) problems.push(pin.problem);
  if (!fs.existsSync(ctx.agePath)) {
    problems.push(`AGE.EXE 真源不在：${relToRepo(ctx.agePath)}`);
  } else {
    const buf = fs.readFileSync(ctx.agePath);
    if (!has(buf, [0x4d, 0x5a])) problems.push(`AGE.EXE 不是 MZ / 是 LFS 指针？：${relToRepo(ctx.agePath)}`);
    if (isLfsPointer(buf)) problems.push(`AGE.EXE 是 LFS 指针（先 git lfs pull）：${relToRepo(ctx.agePath)}`);
    const sha = sha256buf(buf);
    if (pin.sha && sha !== pin.sha) problems.push(`AGE.EXE 的 sha256 与 pin 不符（${sha.slice(0, 12)}… / pin ${pin.sha.slice(0, 12)}…）`);
    age = {
      buf,
      sha256: sha,
      source: `${sourceRel(ctx.agePath, 'corpus/assets/age/AGE.EXE__dumped.sectfix.EXE')}#pin`,
    };
  }

  // ── 产品条目：BIN / AGF / AGE / 字体（AGERC 显式丢弃） ──
  const products = [];
  for (const b of changed.bins) {
    products.push({
      rel: `${BIN_DEST}/${b.name}`,
      buf: b.buf,
      sha256: b.sha256,
      source: `data/translations/patch.json#${b.name} ← 基线 ${b.baseFrom}`,
    });
  }
  for (const a of changed.agfs) {
    if (isLfsPointer(a.buf)) problems.push(`AGF 是 LFS 指针（先 git lfs pull）：${a.file}`);
    products.push({
      rel: `${AGF_DEST}/${a.name}`,
      buf: a.buf,
      sha256: a.sha256,
      source: sourceRel(path.join(ctx.agfDir, a.name), `corpus/assets/ui-agf/${a.name}`),
    });
  }
  if (age) products.push({ rel: AGE_DEST, buf: age.buf, sha256: age.sha256, source: age.source });
  for (const f of fonts.fonts) {
    if (isLfsPointer(f.buf)) problems.push(`字体是 LFS 指针（先 git lfs pull）：${f.file}`);
    if (!(has(f.buf, [0x00, 0x01, 0x00, 0x00]) || has(f.buf, [0x74, 0x72, 0x75, 0x65]) || has(f.buf, [0x4f, 0x54, 0x54, 0x4f]))) {
      problems.push(`字体不是 TTF（magic 不符）：${f.file}`);
    }
    products.push({
      rel: `${FONT_DEST}/${f.name}`,
      buf: f.buf,
      sha256: f.sha256,
      source: sourceRel(path.join(ctx.fontsDir, f.name), `corpus/assets/fonts/${f.name}`),
    });
  }
  // ── 随包插件：allowlist → 入口 + settings.ts + lib/** + resources/plugins/index.json ──
  //   ★ 全部作为 products 进 manifest（自动过 verifyManifest）；缺件 / 坏 id / entry 越界 ⇒
  //     problems ⇒ exit 1，一个文件都不落。
  const pluginAllowlist = readPluginAllowlist(ctx, problems);
  const pluginProducts = collectPluginProducts(ctx, pluginAllowlist, problems);
  products.push(...pluginProducts.products);

  const dup = products.map((p) => p.rel).filter((n, i, a) => a.indexOf(n) !== i);
  if (dup.length) problems.push(`包内条目重名：${[...new Set(dup)].join(', ')}`);
  if (changed.agerc) warnings.push(`AGERC.DLL 已算出但 **v1 不进包**（版本耦合，见 release-packaging.md §5）`);

  // ── 随包文本 + amayui.json 的引用校验 ──
  const { texts, problems: textProblems } = readReleaseTexts(ctx);
  problems.push(...textProblems);
  const productRels = new Set(products.map((p) => p.rel));
  const amayui = texts.find((t) => t.dest === 'amayui.json');
  if (amayui) problems.push(...checkAmayuiJson(amayui, productRels).problems);
  else if (!textProblems.length) problems.push('缺少 amayui.json（产品文本）');

  // ── 平台入口 + `.app` / win 闭包 ──
  // ★ 入口**只有一条路**：`<installRoot>/<平台确定相对路径>`。⛔ 不看 `out/tests/`、
  //   ⛔ 不回退构建树里的 `emulator-lift-gui`、⛔ 不接受任意 `--exe`。
  const entries = [];
  for (const platform of platforms) {
    const entryRel = installEntryRel(platform);
    const exePath = installEntryPath(ctx.installRoot, platform);
    const hasEntry = fs.existsSync(exePath);
    if (!hasEntry) {
      problems.push(
        `${platform}：缺发行入口 ${relToRepo(exePath)}（install tree 里没有 ${entryRel}）—— ` +
          '先跑 `cmake --build <build> --target emulator-lift-gui-stage`（它执行 `cmake --install --component gui`）；' +
          '⛔ 不在构建树里找 GUI 二进制、⛔ 没有 --exe 逃生口',
      );
    }

    let probe = null;
    if (hasEntry) {
      try {
        probe = ctx.probe(exePath);
      } catch (err) {
        problems.push(`${platform}：探针失败：${err.message}`);
      }
      for (const p of probe?.problems ?? []) problems.push(`${platform}：${p}`);
      if (probe) {
        if (platform === 'macos-arm64') {
          if (probe.format !== 'macho') problems.push(`${platform}：入口不是 Mach-O（探针报 ${probe.format}）`);
          if (probe.arch && probe.arch !== 'arm64') problems.push(`${platform} 包要求 arm64，实际 ${probe.arch}`);
          // 核心 dylib 是 `.app` 内依赖（`@rpath/libemulator-lift-aot-core.dylib`），
          // 必须与 `AGE-CN` 同在 `Contents/MacOS/`，并随 `.app` 进 zip。
          const coreDylib = path.join(ctx.installRoot, ...MAC_CORE_DYLIB_REL.split('/'));
          if (!fs.existsSync(coreDylib)) {
            problems.push(`${platform}：install tree 缺 ${MAC_CORE_DYLIB_REL}（核心 dylib 必须与入口同目录、随 .app 进包）`);
          }
          for (const dep of probe.deps ?? []) {
            if (dep.startsWith('/usr/lib/') || dep.startsWith('/System/Library/')) continue;
            if (dep === `@rpath/${CORE_DYLIB_NAME}`) continue; // 合法 app 内依赖；存在性已在上一条确认
            problems.push(
              `${platform}：非系统依赖 ${dep} —— 只允许 @rpath/${CORE_DYLIB_NAME}（必须随 .app 进包）；` +
                '其它非系统 dylib 不在本链的闭包里，先修构建',
            );
          }
        } else if (platform === 'win64') {
          if (probe.format !== 'pe') problems.push(`${platform}：入口不是 PE（探针报 ${probe.format}）`);
          if (probe.arch && probe.arch !== 'x64') problems.push(`${platform} 包要求 x64，实际 ${probe.arch}`);
        }
      }
    }

    const distName = `${PRODUCT}-${versionStem}-${platform}`;
    const base = {
      platform,
      entryRel,
      installRoot: ctx.installRoot,
      distName,
      zipName: `${distName}.zip`,
      versionDir: path.join(ctx.outDir, effectiveVersion ?? 'v0.0'),
      platformDir: path.join(ctx.outDir, effectiveVersion ?? 'v0.0', platform),
      zipPath: path.join(ctx.outDir, effectiveVersion ?? 'v0.0', `${distName}.zip`),
    };
    const manifest = buildManifest({ version: effectiveVersion ?? 'v0.0', platform, products });

    if (platform === 'macos-arm64') {
      // ★ 整棵复制 CMake install tree 的 `.app`：它已含 Info.plist / Resources/AppIcon.icns /
      //   Contents/MacOS/libemulator-lift-aot-core.dylib；package 只核对存在性，
      //   复制完成后再对整个 .app 做一次 ad-hoc 签名。
      const appSource = path.join(ctx.installRoot, APP_NAME);
      const infoPlist = path.join(appSource, 'Contents', 'Info.plist');
      if (hasEntry && !fs.existsSync(infoPlist)) {
        problems.push(`${platform}：install tree 的 ${APP_NAME} 缺 Contents/Info.plist（完整 .app 由 CMake install 产出）`);
      }
      // ★ Info.plist 由 CMake install 产出（固定 12.0）；这里只核对二进制 minos，> 12.0 只 warn。
      const minOs = probe?.minOs ?? null;
      if (hasEntry && !minOs) {
        warnings.push(`${platform}：读不到 Mach-O 的 LC_BUILD_VERSION.minos，无法核对最低系统版本（Info.plist 由 CMake install 产出）`);
      } else if (minOs && compareVersions(minOs, LS_MINIMUM_SYSTEM_VERSION) > 0) {
        warnings.push(
          `${platform}：二进制 minos ${minOs} > ${LS_MINIMUM_SYSTEM_VERSION} —— 12.0 机器上会 dyld 拒绝加载；` +
            '需用 `CMAKE_OSX_DEPLOYMENT_TARGET=12.0` 重建（Info.plist 由 CMake install 产出）',
        );
      }
      entries.push({ ...base, manifest, manifestBuf: manifestBufOf(manifest), exePath, probe, appSource });
    } else {
      const dlls = [];
      if (probe && !Array.isArray(probe.imports)) {
        problems.push(`${platform}：PE 导入表读不出来（探针没给 imports[]）⇒ 算不出 DLL 闭包`);
      } else if (probe?.imports) {
        const closure = resolveWinDlls(ctx, probe.imports);
        problems.push(...closure.problems);
        warnings.push(...closure.warnings);
        dlls.push(...closure.dlls);
      }
      // RC 是另一条工作流（CMake configure 的产物）；这里只做**非阻塞**交叉核对。
      const rc = path.join(ctx.buildDir, 'assets', 'win', 'emulator.rc');
      if (fs.existsSync(rc)) {
        const text = fs.readFileSync(rc, 'utf8');
        const m = /VALUE\s+"FileVersion"\s*,\s*"([^"]*)"/.exec(text);
        const short = String(effectiveVersion ?? '').replace(/^v/, '');
        if (m && short && m[1] !== short) warnings.push(`win RC 的 FileVersion=${m[1]} 与包版本 ${short} 不同源（GUI target 的 RC 由另一条工作流修）`);
      }
      warnings.push('win64 包未在 Windows 上做启动冒烟（GUI 需要桌面）；本链只校验 PE / 导入闭包 / 包形状');
      entries.push({ ...base, manifest, manifestBuf: manifestBufOf(manifest), exePath, probe, dlls });
    }
  }

  return {
    ok: problems.length === 0,
    problems,
    warnings,
    usage: false,
    platform: ctx.platform,
    installRoot: ctx.installRoot,
    version: versionInfo
      ? { ...versionInfo, version: effectiveVersion ?? versionInfo.version, stem: versionStem }
      : null,
    versionStem,
    outDir: ctx.outDir,
    versionDir: path.join(ctx.outDir, effectiveVersion ?? 'v0.0'),
    products,
    plugins: pluginProducts.entries,
    texts,
    entries,
  };
}

/**
 * win 的 DLL 闭包：从 PE 导入表递归算，⛔ 不维护第二份 `WIN_DLLS` 名单。
 * VC 运行库**不随包**（只 warn）；系统 DLL 跳过；其余必须在 buildDir 里找到。
 */
export function resolveWinDlls(ctx, roots) {
  const problems = [];
  const warnings = [];
  const dlls = [];
  const seen = new Set();
  const queue = [...roots];
  const dirFiles = new Map();
  if (fs.existsSync(ctx.buildDir)) {
    for (const name of fs.readdirSync(ctx.buildDir)) dirFiles.set(name.toLowerCase(), name);
  }
  while (queue.length) {
    const imp = queue.shift();
    const raw = String(imp.module ?? '').trim();
    if (!raw) continue;
    const base = raw.toLowerCase().replace(/\.dll$/i, '');
    if (SYSTEM_DLLS.has(base) || base.startsWith('api-ms-win-') || base.startsWith('ext-ms-')) continue;
    if (isRuntimeDll(base)) {
      const note = 'VC 运行库不随包（玩家需装 vc_redist）';
      if (!warnings.includes(note)) warnings.push(note);
      continue;
    }
    if (seen.has(base)) continue;
    seen.add(base);
    const actual = dirFiles.get(`${base}.dll`);
    if (!actual) {
      problems.push(`win64：缺 DLL ${base}.dll（exe 导入闭包里的非系统依赖；期望在 ${relToRepo(ctx.buildDir)}）`);
      continue;
    }
    const file = path.join(ctx.buildDir, actual);
    const buf = fs.readFileSync(file);
    const info = readPeInfo(file);
    problems.push(...info.problems.map((p) => `${actual}：${p}`));
    dlls.push({ name: actual, buf, sha256: sha256buf(buf), source: relToRepo(file) });
    for (const next of info.imports) queue.push(next);
  }
  return { dlls, problems, warnings };
}

// ─────────────────────────────────────────────────────────── 写入（唯一写路径）

function listTree(root, rel = '') {
  const out = [];
  const dir = rel ? path.join(root, rel) : root;
  for (const e of fs.readdirSync(dir, { withFileTypes: true }).sort((a, b) => byteCompare(a.name, b.name))) {
    if (e.name === '.DS_Store' || e.name === '__MACOSX' || e.name.startsWith('._')) continue;
    const next = rel ? `${rel}/${e.name}` : e.name;
    if (e.isDirectory()) out.push(...listTree(root, next));
    else if (e.isFile()) out.push(next);
  }
  return out;
}

function writeFileAt(root, rel, buf, mode = FILE_MODE) {
  const abs = path.join(root, ...rel.split('/'));
  fs.mkdirSync(path.dirname(abs), { recursive: true });
  fs.writeFileSync(abs, buf);
  if (mode !== null) fs.chmodSync(abs, mode);
}

function writeProductsAndTexts(plan, entry, distRoot) {
  for (const p of plan.products) writeFileAt(distRoot, p.rel, p.buf);
  for (const t of plan.texts) writeFileAt(distRoot, t.dest, t.buf);
  writeFileAt(distRoot, MANIFEST_DEST, entry.manifestBuf);
}

/** 写后回读：manifest 的每条 sha256 / size 必须与暂存树里的文件一致 */
function verifyManifest(plan, entry, distRoot) {
  const problems = [];
  const p = path.join(distRoot, ...MANIFEST_DEST.split('/'));
  if (!fs.existsSync(p)) return [`回读缺 ${MANIFEST_DEST}`];
  let doc;
  try {
    doc = JSON.parse(fs.readFileSync(p, 'utf8'));
  } catch (err) {
    return [`回读 ${MANIFEST_DEST} 不是 JSON：${err.message}`];
  }
  if (doc.schema !== 1 || doc.product !== PRODUCT || doc.platform !== entry.platform || doc.version !== entry.manifest.version) {
    problems.push(`${MANIFEST_DEST} 的头字段不对（schema/product/platform/version）`);
  }
  const listed = new Set();
  for (const f of doc.files ?? []) {
    listed.add(f.rel);
    const abs = path.join(distRoot, ...f.rel.split('/'));
    if (!fs.existsSync(abs)) {
      problems.push(`${MANIFEST_DEST} 列了不存在的文件：${f.rel}`);
      continue;
    }
    const buf = fs.readFileSync(abs);
    if (buf.length !== f.size) problems.push(`${f.rel}：size ${buf.length} ≠ manifest ${f.size}`);
    if (sha256buf(buf) !== f.sha256) problems.push(`${f.rel}：sha256 与 manifest 不符`);
  }
  const want = new Set(plan.products.map((x) => x.rel));
  for (const rel of want) if (!listed.has(rel)) problems.push(`${MANIFEST_DEST} 漏了 ${rel}`);
  for (const rel of listed) if (!want.has(rel)) problems.push(`${MANIFEST_DEST} 多出 ${rel}`);
  return problems;
}

/**
 * 读 plan 阶段已经确认过的主可执行。**写完暂存之前**再读一次；`plan` 之后它消失 ⇒ **硬 problem**
 * （P2-2：旧代码 `existsSync` 为假就静默 skip，结果产出没有主可执行的包且 exit 0）。
 */
function readEntryExe(entry, problems) {
  if (!entry.exePath) {
    problems.push(`${entry.platform}：plan 没有给出主可执行路径（入口缺失）`);
    return null;
  }
  try {
    return fs.readFileSync(entry.exePath);
  } catch (err) {
    problems.push(`${entry.platform}：主可执行在 plan 之后消失 / 读不到：${relToRepo(entry.exePath)}（${err.code ?? err.message}）`);
    return null;
  }
}

/**
 * 原样复制 CMake install tree 里的完整 `AmayuiCN.app` 树：`Contents/MacOS/AGE-CN` +
 * 同目录 `libemulator-lift-aot-core.dylib` + `Contents/Info.plist` + `Contents/Resources/AppIcon.icns`
 * + `Contents/_CodeSignature`（package 复制完成后统一生成）。
 * 模式来自固定表（主可执行 0755、其余 0644），⛔ 不用 `fs.stat().mode`。
 */
function copyInstalledApp(entry, appDest, problems) {
  if (!entry.appSource || !fs.existsSync(entry.appSource)) {
    problems.push(
      `${entry.platform}：install tree 里没有 ${APP_NAME}（${entry.appSource ? relToRepo(entry.appSource) : '路径未给出'}）`,
    );
    return false;
  }
  try {
    for (const rel of listTree(entry.appSource)) {
      const buf = fs.readFileSync(path.join(entry.appSource, ...rel.split('/')));
      const mode = rel === `Contents/MacOS/${MAC_EXEC_NAME}` ? MAC_EXEC_MODE : FILE_MODE;
      writeFileAt(appDest, rel, buf, mode);
    }
  } catch (err) {
    problems.push(`${entry.platform}：复制 install tree 的 ${APP_NAME} 失败：${err.code ?? err.message}`);
    return false;
  }
  return true;
}

function writeEntry(ctx, plan, entry, stage) {
  const problems = [];
  const distRoot = path.join(stage, entry.platform, entry.distName);
  fs.mkdirSync(distRoot, { recursive: true });

  if (entry.platform === 'macos-arm64') {
    // 先确认 plan 之后入口没消失（P2-2），再**整棵复制** install tree 的 .app。
    // bundle 内的一切（Info.plist / AppIcon.icns / core dylib / _CodeSignature）都来自 install tree，
    // ⛔ 这里不再写任何 bundle 内文件；签名在复制完成之后统一做一次。
    if (readEntryExe(entry, problems)) {
      const appDest = path.join(distRoot, APP_NAME);
      if (copyInstalledApp(entry, appDest, problems)) {
        // plan 保证过这两件在场；写之前消失 ⇒ 硬红（与主可执行同一条口径）
        for (const rel of ['Contents/Info.plist', `Contents/MacOS/${CORE_DYLIB_NAME}`]) {
          if (!fs.existsSync(path.join(appDest, ...rel.split('/')))) {
            problems.push(`${entry.platform}：install tree 的 ${APP_NAME} 在 plan 之后缺 ${rel}`);
          }
        }
      }
    }
  } else {
    const exeBuf = readEntryExe(entry, problems);
    if (exeBuf) writeFileAt(distRoot, WIN_EXEC_NAME, exeBuf, FILE_MODE);
    for (const d of entry.dlls) writeFileAt(distRoot, d.name, d.buf, FILE_MODE);
  }
  if (problems.length) return { problems, distRoot };
  writeProductsAndTexts(plan, entry, distRoot);
  problems.push(...verifyManifest(plan, entry, distRoot));

  if (problems.length) return { problems, distRoot };

  // mac：对最终 .app 做一次 ad-hoc 签名（--deep 覆盖 core dylib）；CMake install tree 不签名。
  if (entry.platform === 'macos-arm64' && ctx.external && problems.length === 0) {
    const app = path.join(distRoot, APP_NAME);
    const signed = runCapture(distRoot, 'codesign', ['--force', '--deep', '--sign', '-', app]);
    if (signed.error || signed.code !== 0) {
      problems.push(`codesign 失败：${signed.error ?? `退出 ${signed.code}`}`);
    }
  }
  if (problems.length) return { problems, distRoot };

  // zip（此时 .app 已是最终签名态）
  const rels = listTree(distRoot);
  const unix = entry.platform === 'macos-arm64';
  const zipEntries = rels.map((rel) => {
    const data = fs.readFileSync(path.join(distRoot, ...rel.split('/')));
    const e = { name: `${entry.distName}/${rel}`, data };
    if (unix) e.mode = rel === `${APP_NAME}/Contents/MacOS/${MAC_EXEC_NAME}` ? MAC_EXEC_MODE : FILE_MODE;
    return e;
  });
  const zip = buildZip(zipEntries, { unix });
  const zipPath = path.join(stage, entry.zipName);
  fs.writeFileSync(zipPath, zip);

  // 写后回读：条目集合 == 暂存树；逐条字节相等；mac 模式 / 宿主 OS 也断言
  let back;
  try {
    back = readZipEntries(zip);
  } catch (err) {
    return { problems: [`zip 回读失败：${err.message}`], distRoot };
  }
  const want = new Set(rels.map((r) => `${entry.distName}/${r}`));
  for (const n of want) if (!back.some((x) => x.name === n)) problems.push(`zip 回读缺条目：${n}`);
  for (const x of back) if (!want.has(x.name)) problems.push(`zip 回读多出条目：${x.name}`);
  for (const rel of rels) {
    const got = back.find((x) => x.name === `${entry.distName}/${rel}`);
    if (!got) continue;
    if (!got.data.equals(fs.readFileSync(path.join(distRoot, ...rel.split('/'))))) problems.push(`zip 回读不一致：${rel}`);
    if (unix) {
      const wantMode = rel === `${APP_NAME}/Contents/MacOS/${MAC_EXEC_NAME}` ? MAC_EXEC_MODE : FILE_MODE;
      if (got.mode !== wantMode) problems.push(`zip 模式不对：${rel} 是 0o${got.mode.toString(8)}，期望 0o${wantMode.toString(8)}`);
      if (got.madeByOs !== 3) problems.push(`zip 的 version made by OS 不是 Unix（${got.madeByOs}）：${rel}`);
    }
  }

  // mac：解压后再验一次（只读；`ditto` 是允许的外部命令）。
  if (unix && ctx.external && problems.length === 0) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'amayui-pkg-'));
    try {
      const dx = runCapture(tmp, 'ditto', ['-x', '-k', zipPath, tmp]);
      if (dx.error || dx.code !== 0) problems.push(`ditto 解压复验失败：${dx.error ?? `退出 ${dx.code}`}`);
      else {
        const app = path.join(tmp, entry.distName, APP_NAME);
        const exe = path.join(app, 'Contents', 'MacOS', MAC_EXEC_NAME);
        if ((fs.statSync(exe).mode & 0o777) !== MAC_EXEC_MODE) problems.push(`解压后 ${MAC_EXEC_NAME} 不是 0755`);
        const core = path.join(app, 'Contents', 'MacOS', CORE_DYLIB_NAME);
        if (!fs.existsSync(core)) problems.push(`解压后缺 ${CORE_DYLIB_NAME}（核心 dylib 必须随 .app 进 zip）`);
        if (!fs.existsSync(path.join(app, 'Contents', 'Info.plist'))) problems.push('解压后缺 Contents/Info.plist（完整 .app 来自 CMake install）');
      }
    } catch (err) {
      problems.push(`解压复验出错：${err.message}`);
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  }

  return { problems, distRoot, zipPath, zip, bytes: zip.length };
}

/** 提交：先把已存在的旧产物改名备份，再把暂存树 rename 到版本目录；失败全部回滚 */
function commit(plan, stage, entries, warnings) {
  const versionDir = plan.versionDir;
  const created = !fs.existsSync(versionDir);
  fs.mkdirSync(versionDir, { recursive: true });
  const moves = [];
  const prepared = [];
  const backupOf = (target, i) => `${target}.bak-${process.pid}-${i}`;
  try {
    for (const [i, e] of entries.entries()) {
      for (const [target, src] of [
        [path.join(versionDir, e.platform), path.join(stage, e.platform)],
        [path.join(versionDir, e.zipName), path.join(stage, e.zipName)],
      ]) {
        if (!path.resolve(target).startsWith(`${path.resolve(versionDir)}${path.sep}`)) throw new Error(`拒绝写到版本目录之外：${target}`);
        let backup = null;
        if (fs.existsSync(target)) {
          backup = backupOf(target, `${i}-${moves.length}`);
          fs.renameSync(target, backup);
          prepared.push({ target, backup });
        }
        moves.push({ target, src, backup });
      }
    }
  } catch (err) {
    // 备份阶段就失败：把已经改名走的旧产物放回去（不留下"目录被搬空"的半步状态）
    for (const p of [...prepared].reverse()) {
      try {
        if (!fs.existsSync(p.target) && fs.existsSync(p.backup)) fs.renameSync(p.backup, p.target);
      } catch {
        /* 尽力回滚 */
      }
    }
    throw err;
  }
  const done = [];
  try {
    for (const m of moves) {
      fs.renameSync(m.src, m.target);
      done.push(m);
    }
  } catch (err) {
    for (const m of [...done].reverse()) {
      try {
        fs.rmSync(m.target, { recursive: true, force: true });
        if (m.backup) fs.renameSync(m.backup, m.target);
      } catch {
        /* 尽力回滚 */
      }
    }
    for (const m of moves) {
      if (done.includes(m) || !m.backup) continue;
      try {
        if (!fs.existsSync(m.target)) fs.renameSync(m.backup, m.target);
      } catch {
        /* 尽力回滚 */
      }
    }
    if (created) {
      try {
        if (!fs.readdirSync(versionDir).length) fs.rmdirSync(versionDir);
      } catch {
        /* ignore */
      }
    }
    throw err;
  }
  // ★ 替换**已经成功**；备份清理失败只 warning（P2-1）。旧实现把 rmSync 放在 try 之外，
  //   Windows 上旧 zip/目录被占用（EBUSY/EPERM）就会把"包已经换成新的"报成"没写出包"。
  for (const m of moves) {
    if (!m.backup) continue;
    try {
      fs.rmSync(m.backup, { recursive: true, force: true });
    } catch (err) {
      warnings.push(`旧产物备份清理失败（新包已就位，可手工删除 ${relToRepo(m.backup)}）：${err.code ?? err.message}`);
    }
  }
}

/**
 * 唯一写入口。**先算完所有问题再写暂存**；任一平台 / 任一步失败 ⇒ 整棵暂存撤掉，最终目录不动。
 */
export function writePackage(ctx, plan) {
  const warnings = [...plan.warnings];
  if (!plan.ok) return { ok: false, problems: plan.problems, warnings, outputs: [] };
  if (!plan.entries.length) return { ok: false, problems: ['没有可写的平台（平台解析失败？）'], warnings, outputs: [] };

  const createdOut = !fs.existsSync(ctx.outDir);
  fs.mkdirSync(ctx.outDir, { recursive: true });
  const stage = fs.mkdtempSync(path.join(ctx.outDir, '.stage-'));
  let last = null;
  try {
    for (const entry of plan.entries) {
      last = entry;
      const r = writeEntry(ctx, plan, entry, stage);
      if (r.problems.length) return { ok: false, problems: r.problems, warnings, outputs: [] };
    }
    commit(plan, stage, plan.entries, warnings);
    return {
      ok: true,
      problems: [],
      warnings,
      versionDir: plan.versionDir,
      outputs: plan.entries.map((e) => ({
        platform: e.platform,
        dir: path.join(plan.versionDir, e.platform),
        zip: path.join(plan.versionDir, e.zipName),
      })),
    };
  } catch (err) {
    return {
      ok: false,
      problems: [...(last ? [`${last.platform}：`] : []), `落盘过程中出错：${err.code ?? ''} ${err.message}`.trim()],
      warnings,
      outputs: [],
    };
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
    if (createdOut) {
      try {
        if (!fs.readdirSync(ctx.outDir).length) fs.rmdirSync(ctx.outDir);
      } catch {
        /* ignore */
      }
    }
  }
}

/** 给 `--json` 用的可序列化摘要（Buffer 一律折成 sha256 / size） */
export function summarizePlan(plan) {
  return {
    ok: plan.ok,
    platform: plan.platform,
    version: plan.version ? { version: plan.version.version, mark: plan.version.mark, dev: plan.version.dev, stem: plan.version.stem } : null,
    installRoot: plan.installRoot,
    outDir: plan.outDir,
    versionDir: plan.versionDir,
    products: (plan.products ?? []).map((p) => ({ rel: p.rel, sha256: p.sha256, size: p.buf.length, source: p.source })),
    plugins: (plan.plugins ?? []).map((p) => ({ id: p.id, name: p.name ?? '', entry: p.entry, sha256: p.sha256 })),
    texts: (plan.texts ?? []).map((t) => ({ dest: t.dest, source: t.source, sha256: t.sha256, size: t.buf.length })),
    entries: (plan.entries ?? []).map((e) => ({
      platform: e.platform,
      entryRel: e.entryRel,
      installRoot: e.installRoot,
      distName: e.distName,
      zip: e.zipPath,
      platformDir: e.platformDir,
      manifest: e.manifest,
      app: e.platform === 'macos-arm64'
        ? { source: e.appSource, minOs: e.probe?.minOs ?? null }
        : { dlls: e.dlls.map((d) => d.name) },
    })),
    problems: plan.problems,
    warnings: plan.warnings,
  };
}

// ─────────────────────────────────────────────────────────── 自描述

export const DOMAIN = {
  id: 'package',
  title: '发行打包（mac 非沙盒 .app / win zip → dist/release）',
  tool: 'tools/package.mjs',
  data: [
    'apps/emulator-lift/out/gui-stage/（只读：CMake install tree 的完整 `.app` —— mac AmayuiCN.app/{Contents/MacOS/{AGE-CN,libemulator-lift-aot-core.dylib},Contents/Info.plist,Contents/Resources/AppIcon.icns}，签名由 package 最终执行；win AGE-CN.exe）',
    'apps/emulator-lift/out/aot/lift_pin.h（只读：AGE.EXE 的 sha 锚）· out/<DLL>（只读：win 导入闭包）· out/assets/win/emulator.rc（只读：win RC 交叉核对）',
    'data/translations/patch.json + 基线（只读：BIN；逐支复核 resultSha）· corpus/assets/ui-agf/*.AGF（只读：AGF）',
    'corpus/assets/fonts/Amayui-CN_cnjp*.ttf · corpus/assets/age/AGE.EXE__dumped.sectfix.EXE（只读）',
    'release/CHANGELOG.md · release/amayui.json · release/安装说明-模拟器.md（只读：随包文本 / 版本真源）· release/plugins.json（发行插件 allowlist）',
    'dist/release/<ver>/<platform>/ 与 <ver>/<name>.zip（生成物；不入库）',
  ],
  access: 'rw（唯一写入口是 build --write；缺省 dry-run；先算完所有问题再写暂存，失败一个文件都不落）',
};

export const OPERATIONS = [
  { name: 'describe', argv: ['--describe'], mutates: false, summary: '自描述：输入 / 包形状 / manifest / 不变量 / 操作' },
  { name: 'plan', argv: ['--plan'], mutates: false, summary: '打包计划（不落盘）：版本 / 条目 / 缺件 / 警告' },
  { name: 'build', argv: ['--build'], mutates: true, summary: '产出发行包（.app / zip）；加 --write 才落盘' },
];

export const INVARIANTS = [
  {
    id: 1,
    text:
      '发行入口 = CMake install tree（`--install-root`，缺省 `<build-dir>/gui-stage`）里的**确定相对路径**；缺 ⇒ 红；' +
      '⛔ 不在构建树里找 GUI 二进制、⛔ 没有 `--exe` 逃生口',
    enforcedBy: ['installEntryRel() / installEntryPath()', 'planPackage()'],
  },
  { id: 2, text: '输入只读（out/ · corpus/ · data/translations/patch.json · release/）；不构建', enforcedBy: ['planPackage() / writePackage()'] },
  { id: 3, text: '缺件 / 坏件 ⇒ 退出码 1 且**一个文件都不落**（先算完所有问题，再写暂存；失败整棵撤掉）', enforcedBy: ['writePackage() 的暂存 + 回滚', 'tools/test/package.test.mjs'] },
  { id: 4, text: '版本单一真源 = release/CHANGELOG.md 第一节 ⇒ 版本目录 / zip 名 / manifest.version（.app 的 Info.plist 版本由 CMake install 产出，package 不改写）', enforcedBy: ['changelogVersion()'] },
  { id: 5, text: '包内字节真源 = BIN（patch.json + 基线，resultSha 复核）· AGF 入库件 · 字体 / AGE corpus · 文本 release/；**无第二份清单**', enforcedBy: ['collectChanged() · distributionFonts()'] },
  { id: 6, text: 'resources/manifest.json 的 rel/sha256/size 与包内文件逐条一致；source 指回仓库相对真源；无时间戳 / 主机名', enforcedBy: ['verifyManifest()', 'tools/test/package.test.mjs'] },
  { id: 7, text: 'mac 主可执行在 zip 内 mode = 0755，其余 0644；模式来自固定表，不来自 umask', enforcedBy: ['MAC_EXEC_MODE', 'buildZip({unix:true})', 'readZipEntries()'] },
  {
    id: 8,
    text:
      'mac ad-hoc 签名由 package 对最终 `.app` 做**一次** `codesign --force --deep --sign -`；' +
      'CMake install tree 不签名。package ⛔ 不重写 bundle 内任何文件（Info.plist / AppIcon.icns / core dylib 全来自 install tree），' +
      '只整棵复制 `.app` 并打 zip',
    enforcedBy: ['CMake emulator-lift-gui-stage', 'writeEntry() 的整棵复制路径'],
  },
  { id: 9, text: '确定性：同输入 ⇒ 同 zip 字节（固定时间戳 / 条目序 / 模式表；无 generatedAt）', enforcedBy: ['tools/lib/zip.mjs', 'tools/test/package.test.mjs'] },
  { id: 10, text: '默认落点 dist/release/；⛔ 不碰 dist/install / dist/patch / out/ / 真源', enforcedBy: ['DEFAULT_PACKAGE_OUT_DIR'] },
  { id: 11, text: '平台不混用：mac 只收 Mach-O arm64，win 只收 PE32+ x64；`all` 原子；缺 win 产物不产半包', enforcedBy: ['planPackage() 的探针 / 平台循环'] },
  { id: 12, text: 'v1 不 bundle AGERC.DLL / 游戏本体；VC 运行库不随包（只 warn）', enforcedBy: ['planPackage() 显式丢弃 AGERC', 'resolveWinDlls()'] },
  { id: 13, text: '随包插件只认 release/plugins.json 的 allowlist；入口 + settings.ts + lib/** 作为 products 进 manifest，index.json 的 sha256 = 入口字节', enforcedBy: ['readPluginAllowlist() · collectPluginProducts()', 'tools/test/package.test.mjs'] },
];

export function describe() {
  return {
    file: '（无自有 JSON：只读 release/amayui.json / release/plugins.json 等产品文本；生成 resources/manifest.json 与 resources/plugins/index.json）',
    purpose:
      '把 CMake install tree 的 GUI 发行入口 + 同一批翻译件铺成 mac 非沙盒 .app / win zip，' +
      '落 dist/release/<ver>/<platform>/ 与同名 zip；包内资源由 patch.json + 基线、corpus 入库件、' +
      'release/ 文本派生，⛔ 不读 dist/install、不构建。',
    operations: OPERATIONS,
    inputs: [
      'out/gui-stage/（CMake install tree）：mac AmayuiCN.app/（含 Contents/MacOS/{AGE-CN,libemulator-lift-aot-core.dylib}、Info.plist、Resources/AppIcon.icns；package 负责最终签名）；win AGE-CN.exe',
      'out/aot/lift_pin.h · out/<DLL>（win 导入闭包）· out/assets/win/emulator.rc（win RC 交叉核对）',
      'data/translations/patch.json + 基线 · corpus/assets/ui-agf/*.AGF · corpus/assets/fonts/Amayui-CN_cnjp*.ttf · corpus/assets/age/AGE.EXE__dumped.sectfix.EXE',
      'release/CHANGELOG.md · release/amayui.json · release/安装说明-模拟器.md · release/plugins.json · apps/emulator-lift/scripts/plugins/{<entry>,settings.ts,lib/**}',
    ],
    outputs: [
      'dist/release/<ver>/<platform>/<AmayuiCN-<stem>-<platform>>/（分发根）',
      'dist/release/<ver>/<AmayuiCN-<stem>-<platform>>.zip',
      '包内 resources/manifest.json（派生；schema=1；files[].rel/sha256/size/source）',
      '包内 resources/plugins/index.json（派生：{schema:1,plugins:[{id,name?,entry,sha256}]}）+ resources/plugins/**',
    ],
    layout: {
      macos: [
        'AmayuiCN.app/（整棵复制自 CMake install tree）',
        'AmayuiCN.app/Contents/Info.plist',
        'AmayuiCN.app/Contents/MacOS/AGE-CN（0755；install tree 原件）',
        'AmayuiCN.app/Contents/MacOS/libemulator-lift-aot-core.dylib（随 .app 进 zip；最终签名由 package 负责）',
        'AmayuiCN.app/Contents/Resources/AppIcon.icns',
        'amayui.json · fonts/ · resources/{age/AGE.EXE,*.BIN,*.AGF,manifest.json,plugins/**} · 安装说明.md · CHANGELOG.md',
      ],
      win: [
        'AGE-CN.exe + 由 PE 导入闭包算出的 DLL',
        'amayui.json · fonts/ · resources/{age/AGE.EXE,*.BIN,*.AGF,manifest.json,plugins/**} · 安装说明.md · CHANGELOG.md',
      ],
    },
    manifest: {
      schema: 1,
      fields: ['schema', 'product', 'version', 'platform', 'files[].rel', 'files[].sha256', 'files[].size', 'files[].source'],
      rules: [
        'rel 相对**分发根**（distRoot），POSIX 分隔；按 rel 字节序排序',
        'source = 仓库相对真源（⛔ 绝对路径 / 主机名 / 时间戳）',
        'BIN / AGF 摊平在 `resources/` 根（guest 根名 = 文件名；⛔ 不写 `resources/BIN|AGF` 子目录）',
        '不列 manifest.json 自己、不列 .app 内件；包含 BIN / AGF / resources/age/AGE.EXE / fonts/*.ttf；不包含 AGERC.DLL',
      ],
    },
    plugins: {
      allowlist: 'release/plugins.json（发行 allowlist；entry 相对 apps/emulator-lift/）',
      count: pluginAllowlistCount(DEFAULT_RELEASE_DIR),
      layout: [
        'resources/plugins/index.json（派生；sha256 = 入口字节）',
        'resources/plugins/<id>.ts|js|mts（入口）',
        'resources/plugins/settings.ts + resources/plugins/lib/**（共享依赖；保持 lib/ 相对布局）',
        '用户脚本 <distRoot>/plugins/*.ts|js|mts 不在包里（玩家自放；默认禁用，GUI 只在 user_enabled 时装）',
      ],
      rules: [
        '随包插件 = index.json 清单（默认启用；⛔ 不扫 resources/plugins/ 目录）',
        'allowlist 缺件 / 坏 id / entry 越界 ⇒ exit 1，一个文件都不落',
        '全部插件文件作为 products 进 resources/manifest.json（自动过 verifyManifest）',
      ],
    },
    externalCommands: ['codesign', 'ditto', 'otool'],
    invariants: INVARIANTS,
    writePath: '唯一写入口 = `build --write`（先写 <out>/<ver>/.stage-*，回读复验后 rename；失败整棵撤掉）。',
    howTo: [
      'pnpm tools package describe',
      'pnpm tools package plan --platform macos-arm64',
      'pnpm tools package build --platform macos-arm64 --write',
      'node --test tools/test/package.test.mjs',
    ],
  };
}

export function describeText(d = describe()) {
  const L = [];
  L.push('# 发行打包（.app / win zip）—— 自描述（由控制脚本给出，文档不复述 schema）');
  L.push('');
  L.push(`用途：${d.purpose}`);
  L.push('');
  L.push('## 输入（只读）');
  for (const x of d.inputs) L.push(`* ${x}`);
  L.push('');
  L.push('## 产物');
  for (const x of d.outputs) L.push(`* ${x}`);
  L.push('');
  L.push('## 包形状');
  for (const [k, rows] of Object.entries(d.layout)) {
    L.push(`### ${k}`);
    for (const x of rows) L.push(`* ${x}`);
  }
  L.push('');
  L.push('## 插件');
  L.push(`插件清单 ${d.plugins.count ?? '（allowlist 不可读）'} 条（${d.plugins.allowlist}）`);
  for (const x of d.plugins.layout) L.push(`* ${x}`);
  for (const x of d.plugins.rules) L.push(`* ${x}`);
  L.push('');
  L.push('## manifest');
  L.push(`schema = ${d.manifest.schema}；字段：${d.manifest.fields.join(' · ')}`);
  for (const x of d.manifest.rules) L.push(`* ${x}`);
  L.push('');
  L.push('## 不变量（含"谁在守它"）');
  for (const inv of d.invariants) L.push(`${inv.id}. ${inv.text}　—　${inv.enforcedBy.join(' + ')}`);
  L.push('');
  L.push(`外部命令：${d.externalCommands.join(' · ')}（失败必须报出来）`);
  L.push('');
  L.push('## 操作');
  for (const o of d.operations) L.push(`* \`${o.name}\`${o.mutates ? '（会写）' : ''} —— ${o.summary}`);
  L.push('');
  L.push(`写入口：${d.writePath}`);
  L.push('');
  L.push('## 怎么查 / 怎么改');
  for (const h of d.howTo) L.push(`  ${h}`);
  return `${L.join('\n')}\n`;
}
