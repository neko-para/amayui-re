#!/usr/bin/env node
/**
 * tools/package.mjs — **CLI 薄壳**：发行打包（mac 非沙盒 `.app` / win zip）
 *
 * 经派发器：
 *   pnpm tools package describe
 *   pnpm tools package plan  --platform macos-arm64
 *   pnpm tools package build --platform macos-arm64 --write
 * 也可独立跑：`node tools/package.mjs --plan --platform macos-arm64`
 *
 * 模型全在 `lib/package.mjs`（输入 / 形状 / manifest / 不变量都写在那边）；本文件只做
 * "参数 → 模型 → 打印 + 落盘"。★ 缺省 **dry-run**（与 corpus / release / ui-bake 同一口径）。
 * ⛔ 不构建：只读 `apps/emulator-lift/out`；不调用 cmake / ninja / ctest / release pack。
 */
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

import {
  DEFAULT_PACKAGE_OUT_DIR,
  DOMAIN as DOMAIN_DECL,
  OPERATIONS as OPERATIONS_DECL,
  describe,
  describeText,
  loadContext,
  planPackage,
  summarizePlan,
  writePackage,
} from './lib/package.mjs';
import { REPO_ROOT } from './lib/paths.mjs';
import { relToRepo } from './lib/release.mjs';

export const DOMAIN = DOMAIN_DECL;
export const OPERATIONS = OPERATIONS_DECL;
export { describe, describeText };

const HELP = `tools/package.mjs —— 发行打包：mac 非沙盒 .app / win zip（落 dist/release/）

  node tools/package.mjs --describe                 自描述：输入 / 包形状 / manifest / 不变量
  node tools/package.mjs --plan --platform <p>      打包计划（不落盘）
  node tools/package.mjs --build --platform <p> --write   产出发行包（缺 --write = dry-run）

平台
  --platform macos-arm64|win64|all   缺省 = 宿主；all 是**原子**的（缺一件 ⇒ 两平台都不落）

公共选项
  --build-dir <目录>   构建树（缺省 apps/emulator-lift/out；只读）
  --app-dir <目录>     插件 allowlist 的 entry 源根（缺省 apps/emulator-lift；只读）
  --exe <路径>         显式发行入口（覆盖 GUI target 发现；指向 CLI target 时打响亮 warn）
                       ⛔ 默认**绝不**回退 CLI target
  --out <目录>         产物根（缺省 ${path.relative(REPO_ROOT, DEFAULT_PACKAGE_OUT_DIR).split(path.sep).join('/')}；只换根，版本/平台子目录规则不变）
  --version <vX.Y>     覆盖 CHANGELOG 版本（诊断 / 夹具；与 CHANGELOG 不一致时 warn）
  --icon <file.ico>    图标源（缺省 apps/emulator-lift/assets/win/amayui.ico）
  --sign / --no-sign   mac 缺省签名；--no-sign 只给测试（打印「不可分发」）；win 上 --sign 报错
  --write              真的落盘（缺省 dry-run）
  --json               机器可读（计划 / 结果，含 problems / warnings）

夹具 / 诊断用的根覆盖（正常打包不需要）
  --base <目录> --patch <文件> --subs <文件> --manifest <文件>
  --agf-dir <目录> --fonts <目录> --age <文件> --agerc <文件> --release-dir <目录>

★ 缺件 / 坏件 ⇒ 退出码 1 且**一个文件都不落**；先算完所有问题再写暂存，失败整棵撤掉。
★ 外部命令只有 codesign / plutil / ditto / otool；失败会报出来。
`;

function parseArgs(argv) {
  const out = {
    action: null,
    write: false,
    json: false,
    platform: null,
    buildDir: null,
    appDir: null,
    exe: null,
    out: null,
    version: null,
    icon: null,
    base: null,
    patch: null,
    subs: null,
    manifest: null,
    agfDir: null,
    fonts: null,
    age: null,
    agerc: null,
    releaseDir: null,
    sign: true,
    signExplicit: false,
  };
  const takesValue = new Map([
    ['platform', 'platform'],
    ['build-dir', 'buildDir'],
    ['app-dir', 'appDir'],
    ['exe', 'exe'],
    ['out', 'out'],
    ['version', 'version'],
    ['icon', 'icon'],
    ['base', 'base'],
    ['patch', 'patch'],
    ['subs', 'subs'],
    ['manifest', 'manifest'],
    ['agf-dir', 'agfDir'],
    ['fonts', 'fonts'],
    ['age', 'age'],
    ['agerc', 'agerc'],
    ['release-dir', 'releaseDir'],
  ]);
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (['--describe', '--plan', '--build', '--help', '-h'].includes(a)) {
      const next = a === '--help' || a === '-h' ? 'help' : a.replace(/^--/, '');
      if (out.action && out.action !== next) throw new Error(`只能选一个动作（已有 --${out.action}，又给了 ${a}）`);
      out.action = next;
    } else if (a === '--write') out.write = true;
    else if (a === '--json') out.json = true;
    else if (a === '--sign') {
      out.sign = true;
      out.signExplicit = true;
    } else if (a === '--no-sign') {
      out.sign = false;
      out.signExplicit = true;
    } else if (a.startsWith('--')) {
      const k = a.slice(2);
      if (!takesValue.has(k)) throw new Error(`不认识的选项：${a}`);
      const v = argv[++i];
      if (v === undefined) throw new Error(`${a} 需要值`);
      out[takesValue.get(k)] = v;
    } else {
      throw new Error(`多余的位置参数：${a}（平台用 --platform）`);
    }
  }
  if (!out.action) out.action = 'help';
  if (out.action === 'plan' && out.write) throw new Error('--plan 不落盘；要写就用 --build --write');
  if (out.platform !== null && !['macos-arm64', 'win64', 'all'].includes(out.platform)) {
    throw new Error(`--platform 只能是 macos-arm64 / win64 / all（实际：${out.platform}）`);
  }
  return out;
}

function formatPlan(plan) {
  const L = [];
  if (plan.version) L.push(`版本       ${plan.version.version}（${plan.version.mark}） ⇒ ${plan.versionStem}`);
  else L.push('版本       （算不出来）');
  L.push(`平台       ${plan.platform}`);
  L.push(`落点       ${relToRepo(plan.outDir)}/<版本>/<平台>/ + <版本>/<name>.zip`);
  // ★ BIN/AGF 摊平在 `resources/` 根（P0-2），按扩展名数；⛔ 不再按 `resources/BIN|AGF/` 前缀。
  const bins = plan.products.filter((p) => /^resources\/[^/]+\.BIN$/i.test(p.rel)).length;
  const agfs = plan.products.filter((p) => /^resources\/[^/]+\.AGF$/i.test(p.rel)).length;
  const fonts = plan.products.filter((p) => p.rel.startsWith('fonts/')).length;
  const pluginFiles = plan.products.filter((p) => p.rel.startsWith('resources/plugins/')).length;
  L.push(`包内条目   ${plan.products.length}（BIN ${bins} · AGF ${agfs} · 字体 ${fonts} · AGE ${plan.products.some((p) => p.rel === 'resources/age/AGE.EXE') ? 1 : 0} · 插件文件 ${pluginFiles}）`);
  L.push(`插件清单   ${plan.plugins?.length ?? 0} 条（resources/plugins/index.json；随包默认启用）`);
  L.push('           （AGERC.DLL 显式不进包）');
  for (const e of plan.entries) {
    L.push('');
    L.push(`平台产物   ${e.platform}`);
    L.push(`  分发根   <版本>/${e.platform}/${e.distName}/`);
    L.push(`  zip      <版本>/${e.zipName}`);
    if (e.platform === 'macos-arm64') {
      L.push(`  .app     ${e.plist.bundleVersion ? `CFBundleVersion=${e.plist.bundleVersion}` : '（Info.plist 未生成）'} · 图标 ${e.icon?.types.join('/') ?? '（缺）'}`);
      L.push(`  入口     ${e.exePath ? relToRepo(e.exePath) : '（缺）'} · 探针 ${e.probe?.arch ?? '?'} · minos ${e.probe?.minOs ?? '?'}（plist 固定 12.0）`);
    } else {
      L.push(`  入口     ${e.exePath ? relToRepo(e.exePath) : '（缺）'} · 探针 ${e.probe?.arch ?? '?'}`);
      L.push(`  DLL      ${e.dlls.length ? e.dlls.map((d) => d.name).join(' ') : '（闭包未算出 / 缺 Windows 产物）'}`);
    }
    L.push(`  manifest ${e.manifest.files.length} 条（rel 字节序）`);
  }
  L.push('');
  L.push('包内文本   amayui.json · 安装说明.md（← 安装说明-模拟器.md）· CHANGELOG.md');
  return `${L.join('\n')}\n`;
}

function formatResult(res) {
  const L = [];
  if (res.ok) {
    L.push('✔ 已写出：');
    for (const o of res.outputs) {
      L.push(`  目录  ${relToRepo(o.dir)}`);
      L.push(`  zip   ${relToRepo(o.zip)}`);
    }
  } else {
    L.push('✖ 没有写出任何包。');
  }
  return `${L.join('\n')}\n`;
}

function report(kind, items) {
  if (!items.length) return;
  process.stderr.write(`\n${kind}（${items.length} 条）：\n`);
  for (const x of items.slice(0, 60)) process.stderr.write(`   - ${x}\n`);
  if (items.length > 60) process.stderr.write(`   … 还有 ${items.length - 60} 条\n`);
}

/** 把 CLI 解析结果 + 注入项（测试用）拼成模型上下文 */
function contextOf(args, inject) {
  return loadContext({
    platform: args.platform ?? undefined,
    buildDir: args.buildDir ?? undefined,
    appDir: args.appDir ?? undefined,
    exe: args.exe ?? undefined,
    out: args.out ?? undefined,
    icon: args.icon ?? undefined,
    patch: args.patch ?? undefined,
    subs: args.subs ?? undefined,
    base: args.base ?? undefined,
    manifest: args.manifest ?? undefined,
    agfDir: args.agfDir ?? undefined,
    fonts: args.fonts ?? undefined,
    age: args.age ?? undefined,
    agerc: args.agerc ?? undefined,
    releaseDir: args.releaseDir ?? undefined,
    version: args.version ?? undefined,
    sign: args.sign,
    signExplicit: args.signExplicit,
    external: inject.external,
    probe: inject.probe,
  });
}

export function main(argv = process.argv.slice(2), inject = {}) {
  let args;
  try {
    args = parseArgs(argv);
  } catch (err) {
    process.stderr.write(`用法错误：${err.message}\n\n${HELP}`);
    return 2;
  }

  if (args.action === 'help') {
    process.stdout.write(HELP);
    return 0;
  }
  if (args.action === 'describe') {
    if (args.json) process.stdout.write(`${JSON.stringify(describe(), null, 2)}\n`);
    else process.stdout.write(describeText());
    return 0;
  }

  const ctx = contextOf(args, inject);
  if (ctx.usageError) {
    process.stderr.write(`用法错误：${ctx.usageError}\n`);
    return 2;
  }
  if (args.signExplicit && args.sign && ['win64', 'all'].includes(ctx.platform)) {
    process.stderr.write('用法错误：win64 包不支持 --sign（win 没有 ad-hoc 签名这一档；mac 缺省才签）\n');
    return 2;
  }

  let plan;
  try {
    plan = planPackage(ctx);
  } catch (err) {
    process.stderr.write(`打包计划算不出来：${err.code ?? ''} ${err.message}\n`);
    return 1;
  }
  if (args.action === 'plan') {
    if (args.json) process.stdout.write(`${JSON.stringify(summarizePlan(plan), null, 2)}\n`);
    else {
      process.stdout.write(formatPlan(plan));
      report('警告', plan.warnings);
      report('✖ 问题', plan.problems);
      if (!plan.ok) process.stderr.write('\n计划不完整：一个文件都不会落。\n');
    }
    return plan.ok ? 0 : 1;
  }

  // build：缺省 dry-run
  if (!args.write) {
    if (args.json) {
      process.stdout.write(`${JSON.stringify({ ...summarizePlan(plan), dryRun: true }, null, 2)}\n`);
    } else {
      process.stdout.write(formatPlan(plan));
      report('警告', plan.warnings);
      report('✖ 问题', plan.problems);
      process.stdout.write('\n（dry-run：加 --write 才落盘）\n');
    }
    return plan.ok ? 0 : 1;
  }

  let res;
  try {
    res = writePackage(ctx, plan);
  } catch (err) {
    res = { ok: false, problems: [`落盘过程中出错：${err.code ?? ''} ${err.message}`], warnings: plan.warnings, outputs: [] };
  }
  if (args.json) {
    const summary = summarizePlan(plan);
    process.stdout.write(
      `${JSON.stringify({ ...summary, ok: res.ok, outputs: res.outputs, problems: res.problems, warnings: res.warnings }, null, 2)}\n`,
    );
  } else {
    process.stdout.write(formatPlan(plan));
    report('警告', res.warnings);
    report('✖ 问题', res.problems);
    process.stdout.write(formatResult(res));
  }
  return res.ok ? 0 : 1;
}

const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
  try {
    process.exitCode = main() ?? 0;
  } catch (err) {
    process.stderr.write(`ERROR: ${err.stack ?? err.message}\n`);
    process.exitCode = 2;
  }
}
