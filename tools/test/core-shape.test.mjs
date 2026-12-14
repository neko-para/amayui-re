/** @env pure @kind gate @why 插件运行时的核心（C1b 的新文件）里长出 plan 状态机 —— 用户点名的"emulator 内 plan VM"成本又回来了；或者 `Context` 又拿到了 `TriggerRunner`（回调能递归 pump / 绕过"返回值替换集合"） */
/**
 * `apps/emulator-lift` 插件运行时**核心**的源码形态守卫（纯文本，不构建、不跑 exe）。
 *
 * 引用：`REQ-01M7T0VJPG2S0RZ1HNWW0HH3HY` 的 C1b / C1c；合同 `docs/03-emulator/plugin-runtime.md`
 * §6 行 1 / 5；施工图 `.tmp/plugin-runtime/c1-design-review.md` §7.2（本文件就是那一段的落地；
 * C1c 追加 `intent*` / `edit_sink*` / `engine_read.h` 七个文件）。
 *
 * ## 判据（红了意味着什么）
 * ① **白名单逐文件读**（⛔ 不是扫目录）：`src/` 下各层（core / host / ui / win32-obj）是**共用**目录（套件 / shim 的邻居），
 *    扫目录会把配方执行器自己的文件也算成"核心" ⇒ 只能显式列。另有一条**地板**：
 *    白名单里每个文件都必须存在且非空 —— 否则改名 / 搬走之后本守卫会**静默变绿**（扫空集合）。
 * ② **核心不许出现 plan 状态机的标识符**：`class InputPlan` / `InputPlan::` /
 *    `input_plan.cpp`（**文件名**，⛔ 不是裸 `input_plan`：核心必须 include `input_point.h`）/
 *    `recipe.h` / `RecipeOutcome` / `StepKind` / `struct Step` / `next_` / `applied_` /
 *    `traceStepConsumed`。
 *    ★ **为什么这些词**：它们逐个都是"配方 VM 的形状"（当前步 / 已施加 / 步骤种类 / 消费 trace）。
 *      C1b 的 trigger 语义只需要"armed 集合 + per-arm 槽"，C1c 的 Intent 语义只需要"两级队列 +
 *      写预算"，两者都**不需要**任何"当前步"概念。
 *    ⛔ **不要禁 `pending`**：`PendingRelease` / `pending_` 是指针待抬起队列（`PointerCore` 的正当
 *      成员，合同 §6 行 1 的 `pending` 是词法不精确）；禁了会把正当实现挡在门外。
 *    ★ **只扫代码**（`stripComments` 剥 `//` 行注释与块注释；字符串 / 字符字面量原样保留）：
 *      注释里**必须**能写出"这一段与配方执行器的 `atPoint` 同形 / 不同"这类说明 —— 把注释也算进去，
 *      "解释判据"本身就会变成违规。C1a 的 `input_point.h` / `pointer_core.*` 就是被旧口径挡在门外的
 *      （8 命中**全在注释**、代码行 0 命中）⇒ 文件集合漏了 3 个 = 守卫缺口。
 *      字符串字面量**不剥**：`"InputPlan::"` 出现在代码里仍是命中（那不是注释，是第二套名字）。
 *      剥注释时**保留换行** ⇒ 报出的行号与源文件一致。
 * ③ **`Context` 不认识 `TriggerRunner`**：`ctx.trigger` 必须是 **`TriggerFactory*`**（施工图 §4.3）。
 *    否则回调里能 `runner.atPoint(...)` 递归、或绕过"返回值完整替换集合"的语义 ——
 *    那是"一个能力两处实现"的入口，而且**没有运行期症状**。
 * ⑦ **`instr_hook` 的代码里 0 命中 `quickjs`**（S2a）：反向 sink 只能是函数指针 + 纯值。
 * ⑧ **每个 host→JS 入口都含 `JS_Call(` + `drainPendingJobs(`**（S2a）：漏 drain ⇒ continuation
 *    落到下一个入口；全文件 `JS_Call(` 白名单 = 10 处（4 个入口 + 2 个宿主值构造 + 4 个异步面），新增必须登记。
 *
 * ## 为什么现在就要它（⛔ 不要推迟到 C2/C4）
 * C1b 一落地，"核心没长出 plan VM"就是**当天**可被静默破坏的性质（下一个人给 trigger 加个
 * `step`/`next` 字段不会有任何症状）。词表已经足够精确 ⇒ 先钉住。
 *
 * ## 反向自检
 * 判据函数对本文件的假文本与真实文件是**同一份**；用例 ② 往假文本里注入 `next_` 必须被报出来
 * （否则"0 命中"只是个恒真断言），并分别钉住 `stripComments` 的两侧：
 * `// InputPlan::fake()` **不**命中 / `InputPlan::fake();` 命中 / 块注释不命中且行号不漂。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);

/** ★ 白名单 = C1a/C1b/C1c 落地的核心文件（逐文件读；⛔ 不要改成扫目录）。 */
const CORE_FILES = [
  // ── C1a：`InputPlan : PointerCore` 抽出来的共享实现 —— C1b/C1c 的核心直接继承它，
  //    所以它同样"不许长出配方状态机"（文件集合漏了这 3 个 = 守卫缺口，见头注 ②）。
  'apps/emulator-lift/src/core/input_point.h',
  'apps/emulator-lift/src/win32-obj/pointer_core.h',
  'apps/emulator-lift/src/win32-obj/pointer_core.cpp',
  'apps/emulator-lift/src/host/budget.h',
  'apps/emulator-lift/src/host/budget.cpp',
  // ── C1c：Intent（插件侧 Input）+ EditSink（Edit）+ EngineRead（只读）+ executor（唯一 pump）──
  'apps/emulator-lift/src/ui/intent.h',
  'apps/emulator-lift/src/ui/intent_queue.h',
  'apps/emulator-lift/src/ui/intent_queue.cpp',
  'apps/emulator-lift/src/ui/intent_executor.h',
  'apps/emulator-lift/src/ui/intent_executor.cpp',
  'apps/emulator-lift/src/ui/engine_read.h',
  'apps/emulator-lift/src/ui/edit_sink.h',
  'apps/emulator-lift/src/ui/edit_sink.cpp',
  // ── C2a：读点观察者（核心面；`input.h` 四个投递口的第二个接收者）+ 插件适配层 ──
  //   ★ `src/plugin/**` 为什么在这个白名单里：它是 **guest 写 / 输入施加**的**第二入口**面 ——
  //     一旦它自己直接 `input::*` 或 `writeGlobal`（而不是只经 `IntentQueue` / `EditSink`），
  //     就又多了一条施加路径，而且**没有运行期症状**（合同 §6 行 11 / 22）。
  //   ★ 这些文件逐文件列出（⛔ 不扫目录）：`src/plugin/` 将来会长出 C2b/C2c 的东西，
  //     扫目录会把它们一并算成"核心"。
  'apps/emulator-lift/src/core/read_point.h',
  // ★ 2026-11-25：`ctx.appdata` / `ctx.config` 的**值类型头**（语言无关；插件宿主 I/O 的词汇）。
  //   它们不是 `src/plugin/**`，但同属"插件能碰到的第二入口面" ⇒ 显式登记（⑥ 的覆盖检查也点名）。
  'apps/emulator-lift/src/ui/appdata.h',
  'apps/emulator-lift/src/ui/config.h',
  'apps/emulator-lift/src/plugin/plugin_host.h',
  'apps/emulator-lift/src/plugin/plugin_host.cpp',
  // ★ 2026-11-25：`ctx.appdata` 的宿主实现（只读 stat；appdata-only）。它是**第二入口**面的近邻
  //   （宿主 I/O），同样逐文件登记 ⇒ 新增 `src/plugin/**` 文件漏登记时 ⑥ 会红。
  'apps/emulator-lift/src/plugin/plugin_appdata.h',
  'apps/emulator-lift/src/plugin/plugin_appdata.cpp',
  // ★ 2026-11-25：`ctx.config` 的宿主实现（`<--appdata>/plugin-config.json`；PIMPL 藏 nlohmann）。
  //   它也是**宿主 I/O** 面（与 appdata 同一条：插件能碰到的文件系统只经宿主）⇒ 逐文件登记。
  'apps/emulator-lift/src/plugin/plugin_config.h',
  'apps/emulator-lift/src/plugin/plugin_config.cpp',
  // ★ 2026-11-28（B 片）：`ctx.patch` 的 ADV 日文反查索引（manifest 白名单 + 逐脚本懒加载）与
  //   它的**语言无关值头**。索引是宿主 I/O（第二个 include nlohmann 的插件 TU）⇒ 同样逐文件登记；
  //   `ui/patch_view.h` 是值类型头（⛔ 无 nlohmann / ⛔ 无 JS），与 `ui/config.h` 同一条。
  'apps/emulator-lift/src/plugin/plugin_patch_index.h',
  'apps/emulator-lift/src/plugin/plugin_patch_index.cpp',
  'apps/emulator-lift/src/ui/patch_view.h',
  'apps/emulator-lift/src/plugin/guest_read.h',
  'apps/emulator-lift/src/plugin/guest_read.cpp',
  // ★ S1（2026-11-25）：`--plugin <id|path>` 的纯解析器（id 语法 + 两处非递归根）。它不碰 guest /
  //   输入 / 文件写入，但它在 `src/plugin/**` 下 ⇒ 照 ⑥ 的覆盖检查**逐文件登记**（漏登记会红）。
  'apps/emulator-lift/src/plugin/plugin_search.h',
  'apps/emulator-lift/src/plugin/plugin_search.cpp',
  // ★ 随包插件清单（`resources/plugins/index.json`）的纯解析 / 纯决策，以及插件脚本 BIN 注册
  //   （`ctx.mountScriptBins`：合成 zone-6 扩展索引 / 影子或虚拟挂载）与插件私有脚本 opcode
  //   `0x3F2` 的业务层（opcode / operands / format / 一次性表项安装）。它们都在 `src/plugin/**`
  //   下、同属"插件能施加 guest / 宿主 I/O"的第二入口面 ⇒ 照 ⑥ 逐文件登记。
  'apps/emulator-lift/src/plugin/plugin_index.h',
  'apps/emulator-lift/src/plugin/plugin_index.cpp',
  'apps/emulator-lift/src/plugin/plugin_script_bins.h',
  'apps/emulator-lift/src/plugin/plugin_script_bins.cpp',
  'apps/emulator-lift/src/plugin/plugin_script_format.h',
  'apps/emulator-lift/src/plugin/plugin_script_format.cpp',
  'apps/emulator-lift/src/plugin/plugin_script_opcode.h',
  'apps/emulator-lift/src/plugin/plugin_script_opcode.cpp',
  'apps/emulator-lift/src/plugin/plugin_script_opcode_install.h',
  'apps/emulator-lift/src/plugin/plugin_script_opcode_install.cpp',
  'apps/emulator-lift/src/plugin/plugin_script_operands.h',
  'apps/emulator-lift/src/plugin/plugin_script_operands.cpp',
];

/** ★ 核心不许出现的词（每条都是"配方 VM 的一个形状"；理由见头注 ②）。 */
const CORE_FORBIDDEN = [
  'class InputPlan',
  'InputPlan::',
  'input_plan.cpp',
  'recipe.h',
  'RecipeOutcome',
  'StepKind',
  'struct Step',
  'next_',
  'applied_',
  'traceStepConsumed',
];

/**
 * ★ **插件适配层专属**禁用词（合同 `plugin-runtime.md` §6 行 11 / 22；C2a 复审 F4）。
 *
 * 判据（红了意味着什么）：`src/plugin/**` 是"guest 写 / 输入施加"的**第二入口**面 ——
 *   · `quickjs.h` / `quickjs_value.h` ⇒ 第二个 QJS TU（§6 行 11 明的编译约束）；
 *   · `input::` ⇒ 绕过 `IntentQueue` 直接施加输入（第二个施加点）；
 *   · `writeGlobal` ⇒ 绕过 `EditSink` 直接写 guest。
 *   这三条**现在都是零命中**（只出现在注释里），但它们正是"下一次改动不会有症状"的那一类。
 *
 * ★ 为什么**不能**并进 `CORE_FORBIDDEN`：`intent_executor.cpp` / `pointer_core.cpp` 合法调用
 *   `input::releaseProgram` / `input::mouseMove`（它们是施加层的**实现**，不是插件）；
 *   `edit_sink.cpp` 里 `writeGlobal` 是 Edit 的唯一实现。⇒ 只对 `src/plugin/**` 生效。
 */
const PLUGIN_FORBIDDEN = ['quickjs.h', 'quickjs_value.h', 'input::', 'writeGlobal'];

/** 白名单里属于插件适配层的那些（按路径过滤，⛔ 不手写第二份清单）。 */
const PLUGIN_FILES = CORE_FILES.filter((rel) => rel.includes('/src/plugin/'));

function read(rel) {
  return fs.readFileSync(new URL(rel, ROOT), 'utf8');
}

/** 判据本体（纯函数；真实文件与注入的假文本**同一份**）。返回 `{line, token, text}` 列表。 */
function forbiddenHits(text, tokens = CORE_FORBIDDEN) {
  const hits = [];
  const lines = stripComments(text).split('\n');
  for (let i = 0; i < lines.length; i += 1) {
    for (const token of tokens) {
      if (lines[i].includes(token)) hits.push({ line: i + 1, token, text: lines[i].trim() });
    }
  }
  return hits;
}

/**
 * 剥 C++ 注释、**保留字符串 / 字符字面量**（`"//"` 里的 `//` 不是注释；`"InputPlan::"` 仍是命中）。
 *
 * ★ 为什么需要它（M2）：判据只该管**代码**。核心的注释必须能写"这一段与配方执行器的 `atPoint`
 *   同形"，否则"解释判据"本身就成了违规 —— C1a 的 3 个文件正是这样被挡在门外的（8 命中全在注释）。
 * ★ 剥块注释时**把换行还回去**：`forbiddenHits` 用 `split('\n')` 报行号，行号漂了定位就没用了。
 * ★ **C++14 数字分隔符不是字符字面量**（`2'000'000ull` / `100'000u`，`budget.h:19/21`）：`'` 的**左右
 *   都是数字**时原样输出、不进字符字面量状态。否则 `100'000u` 会被当成第 3 个 `'`（奇数）⇒ 从那里到
 *   文件尾整段被当成"字符串"⇒ 尾部注释**没被剥**（方向只会假红，但会误导改守卫的人）。
 * ★ 自证：用例 ② 的反自检（`//` 不命中 / 块注释不命中 / 代码命中 / 字符串字面量仍命中 /
 *   字符串里的 `//` 不被当注释 / 跨行块注释后行号不漂 / 数字分隔符之后注释仍被剥）—— 每条钉住一侧。
 */
function stripComments(text) {
  /** C++14 数字分隔符的判据：`'` 的两侧**都是 ASCII 数字**（`2'000'000ull` / `0xFF'FF`）。 */
  const isDigit = (ch) => ch !== undefined && ch >= '0' && ch <= '9';
  let out = '';
  let i = 0;
  while (i < text.length) {
    const c = text[i];
    // ★ 先判数字分隔符（在字符字面量之前）：否则 `100'000u` 的 `'` 会开启一个字符字面量，
    //   吃掉后面整段代码（连注释一起不剥 ⇒ 见头注）。
    if (c === "'" && isDigit(text[i - 1]) && isDigit(text[i + 1])) {
      out += c;
      i += 1;
      continue;
    }
    if (c === '"' || c === "'") {
      const quote = c;
      out += c;
      i += 1;
      while (i < text.length) {
        const d = text[i];
        out += d;
        i += 1;
        if (d === '\\') {
          if (i < text.length) {
            out += text[i];
            i += 1;
          }
          continue;
        }
        if (d === quote) break;
      }
      continue;
    }
    if (c === '/' && text[i + 1] === '/') {
      while (i < text.length && text[i] !== '\n') i += 1;
      continue; // 行尾换行留给下一轮原样带出（⇒ 行号不漂）
    }
    if (c === '/' && text[i + 1] === '*') {
      i += 2;
      while (i < text.length && !(text[i] === '*' && text[i + 1] === '/')) {
        if (text[i] === '\n') out += '\n';
        i += 1;
      }
      i += 2;
      continue;
    }
    out += c;
    i += 1;
  }
  return out;
}

test('① 白名单文件都在、都非空（改名 / 搬走 ⇒ 不许静默扫空集合）', () => {
  const missing = [];
  for (const rel of CORE_FILES) {
    const url = new URL(rel, ROOT);
    if (!fs.existsSync(url)) {
      missing.push(`${rel}（不存在）`);
      continue;
    }
    if (read(rel).trim() === '') missing.push(`${rel}（空文件）`);
  }
  assert.deepEqual(missing, [], `插件运行时核心的白名单文件缺失（本守卫会因此扫空集合而恒绿）：\n  ${missing.join('\n  ')}`);
});

test('② 核心的每个文件里 0 命中 plan 状态机标识符', () => {
  const reported = [];
  for (const rel of CORE_FILES) {
    for (const hit of forbiddenHits(read(rel))) {
      reported.push(`${rel}:${hit.line}: ${hit.token}  ← ${hit.text}`);
    }
  }
  assert.deepEqual(
    reported,
    [],
    '插件运行时核心里出现了配方 VM 的形状（用户点名的"emulator 内 plan VM"成本又回来了）：\n  ' +
      reported.join('\n  '),
  );

  // ★ 反向自检：判据不是恒真 —— 注入一个禁用词必须被点名（且只在那一行）。
  const probe = forbiddenHits('void f() {\n    next_ = 0;\n}\n');
  assert.equal(probe.length, 1, '注入 `next_` 必须恰好被报一条（否则上面的"0 命中"是恒真断言）');
  assert.equal(probe[0].token, 'next_');
  assert.equal(probe[0].line, 2);

  // ★ **只扫代码**的两侧（否则"白名单里 0 命中"可能只是"没扫到"或"连注释一起放过"）：
  assert.equal(
    forbiddenHits('// InputPlan::fake()\n').length,
    0,
    '`//` 行注释里的引用**不许**命中（注释必须能解释"这里与配方执行器不同"）',
  );
  assert.equal(
    forbiddenHits('/* InputPlan::fake() */\n').length,
    0,
    '`/* … */` 块注释同理（口径必须与 `//` 一致，否则只剩一半）',
  );
  assert.equal(
    forbiddenHits('void f() { InputPlan::fake(); }\n').length,
    1,
    '**代码行**里的 `InputPlan::` 必须命中（否则剥注释把判据剥没了）',
  );
  assert.equal(
    forbiddenHits('const char* s = "InputPlan::fake";\n').length,
    1,
    '字符串字面量**不是**注释：`"InputPlan::"` 仍是命中（那代表代码里真有第二套名字）',
  );
  assert.equal(
    forbiddenHits('const char* u = "// next_";\n').length,
    1,
    '字符串里的 `//` 不许被当成注释（否则串里的禁用词会被静默漏掉 ⇒ 判据被剥注释剥没了）',
  );
  const spanned = forbiddenHits('/* 块注释\n   跨了两行 */\nnext_ = 0;\n');
  assert.equal(spanned.length, 1, '跨行块注释之后仍要命中');
  assert.equal(spanned[0].line, 3, '剥块注释必须保留换行 ⇒ 行号与源文件一致（否则定位没意义）');

  // ★ C++14 **数字分隔符**（`budget.h:19/21` 的 `2'000'000ull` / `100'000u`）不是字符字面量：
  //   它后面的 `//` 注释必须照样被剥，它后面的代码行也必须照样被扫（⛔ 不许整段被当成字符串）。
  const digitSep = forbiddenHits("auto v = 100'000u;  // InputPlan::fake()\nnext_ = 0;\n");
  assert.equal(digitSep.length, 1, '数字分隔符之后的 `//` 注释仍要被剥（只该命中第 2 行的 `next_`）');
  assert.equal(digitSep[0].token, 'next_');
  assert.equal(digitSep[0].line, 2, '数字分隔符不许吃掉后续行（否则 budget.h 尾部整段"不是代码也不是注释"）');
  // 反向：真正的字符字面量仍是字面量（`'x'` 之后的代码照扫，`'` 里的词不被当代码）。
  const charLit = forbiddenHits("const char q = 'x';\nnext_ = 0;\n");
  assert.equal(charLit.length, 1, '真字符字面量仍按字面量处理（第 2 行照扫）');
  assert.equal(charLit[0].line, 2);

  // ★ 反"剥过头"（否则"0 命中"可能只是把代码一起剥掉了）：逐文件钉两条骨架不变量 ——
  //   ① 行数不变（⇒ 报出的行号可定位）；② 仍看得到 `#pragma` / `#include`（真代码没被吞）。
  const skeleton = [];
  for (const rel of CORE_FILES) {
    const raw = read(rel);
    const code = stripComments(raw);
    if (code.split('\n').length !== raw.split('\n').length) skeleton.push(`${rel}：剥注释后行数变了`);
    if (!/#(?:pragma|include)/.test(code)) skeleton.push(`${rel}：剥注释后看不到 #pragma / #include（代码被一起剥掉了）`);
  }
  assert.deepEqual(skeleton, [], `剥注释把代码剥掉了（⇒ 本守卫会静默变瞎）：\n  ${skeleton.join('\n  ')}`);
});

test('④ `src/plugin/**` 不 include quickjs、不调 `input::` / `writeGlobal`（§6 行 11 / 22）', () => {
  // ★ 白名单必须**真的**覆盖到插件层：过滤后为空 ⇒ 本用例会"扫空集合"而恒绿。
  assert.ok(PLUGIN_FILES.length > 0, 'PLUGIN_FILES 为空 ⇒ 本守卫会扫空集合而恒绿（白名单被改名/搬走了？）');
  const reported = [];
  for (const rel of PLUGIN_FILES) {
    for (const hit of forbiddenHits(read(rel), PLUGIN_FORBIDDEN)) {
      reported.push(`${rel}:${hit.line}: ${hit.token}  ← ${hit.text}`);
    }
  }
  assert.deepEqual(
    reported,
    [],
    '插件适配层里出现了第二 QJS TU / 第二施加点（合同 §6 行 11 / 22；C2a 复审 F4）：\n  ' +
      reported.join('\n  '),
  );

  // ★ 反向自检（否则"0 命中"可能只是判据写错了）：注入三种词各一条必须被点名，且**只在那一行**；
  //   而**注释**里的同名词不许命中（注释必须能解释"为什么这里不调 input::"）。
  for (const token of PLUGIN_FORBIDDEN) {
    const probe = forbiddenHits(`void f() {\n    ${token} x;\n}\n`, PLUGIN_FORBIDDEN);
    assert.ok(probe.length >= 1, `注入 \`${token}\` 必须被报出来（否则本用例是恒真断言）`);
    assert.equal(probe[0].line, 2, `注入 \`${token}\` 的报点行号必须是 2（剥注释不能漂行）`);
  }
  assert.equal(
    forbiddenHits('// 这里不调 input:: / writeGlobal，也不 include "quickjs.h"\n', PLUGIN_FORBIDDEN).length,
    0,
    '注释里的 `input::` / `writeGlobal` / `quickjs.h` **不许**命中（否则解释判据本身就违规）',
  );
  assert.equal(
    forbiddenHits('const char* s = "input::mouseMove";\n', PLUGIN_FORBIDDEN).length,
    1,
    '字符串字面量**不是**注释：`"input::"` 仍要命中（那代表代码里真有第二个施加点）',
  );
});

test('⑤ `quickjs.h` 的 include 图只有一条：`ui/quickjs_value.h` → `ui/script_quickjs.cpp`（§6 行 11）', () => {
  const SRC = new URL('apps/emulator-lift/src/', ROOT);
  const files = [];
  const walk = (dir) => {
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      const child = new URL(`${entry.name}${entry.isDirectory() ? '/' : ''}`, dir);
      if (entry.isDirectory()) {
        walk(child);
      } else if (/\.(h|cpp)$/.test(entry.name)) {
        files.push(child);
      }
    }
  };
  walk(SRC);
  const hit = (needle) =>
    files
      // ★ 只看**代码**（`stripComments`）：`script_quickjs.cpp` 的头注里就**写着** `` `#include "quickjs.h"` ``
      //   这句解释 —— 把注释算进来会把它判成"第二个 include 点"（假红）。
      .filter((url) => stripComments(fs.readFileSync(url, 'utf8')).includes(needle))
      .map((url) => url.pathname.replace(/^.*\/src\//, 'src/'))
      .sort();
  // ★ `quickjs.h` 只许被**一个**头 include（`ui/quickjs_value.h` 是唯一边界；⛔ 不许第二个 TU）。
  assert.deepEqual(
    hit('#include "quickjs.h"'),
    ['src/ui/quickjs_value.h'],
    '`quickjs.h` 的 include 点必须**恰好**是 `src/ui/quickjs_value.h`（第二个 include 点 = 第二个 QJS TU）',
  );
  // ★ 那个边界头只许被**一个** TU 消费（`script_quickjs.cpp`）⇒ 全仓只有一个 TU 认识 JS 类型。
  assert.deepEqual(
    hit('#include "ui/quickjs_value.h"'),
    ['src/ui/script_quickjs.cpp'],
    '`ui/quickjs_value.h` 的消费者必须**恰好**是 `src/ui/script_quickjs.cpp`（否则 JS 类型面扩散）',
  );
  // ★ 反向自检：判据不是"walk 没读到文件"—— 至少要有几十个源文件，且必须包含那两条边的两端。
  assert.ok(files.length > 50, `walk 只读到 ${files.length} 个源文件（路径/扩展名写错了？）`);
  assert.ok(hit('#include "core/x86.h"').length > 0, '反向自检：连 `core/x86.h` 都读不到 ⇒ walk 坏了');
});

test('⑦ `instr_hook` 的**代码**里 0 命中 `quickjs`（反向 sink 必须是无 JS 类型的函数指针）', () => {
  // ★ S2a：`src/host/instr_hook.{h,cpp}` 是"指令点 → ui 层 JS"的**反向通道**的宿主半。
  //   它**不认识 JS**：sink 的签名全是 `void*` + 函数指针（`InstrHit` 是纯值）。
  //   红了 = 有人把它写成"include quickjs 直接跑 JS" ⇒ 第二个 QJS TU + runtime 依赖 ui 层，
  //   同时 `ui/quickjs_value.h` 的唯一消费者不再唯一（⑤ 也会跟着红，但 ⑤ 的失败文案会误导）。
  // ★ 为什么**必须单独加**（不能只塞进 `CORE_FILES`）：`instr_hook.*` 不在那个白名单里
  //   （它不属于 C1b/C1c 的核心集合），而 `PLUGIN_FORBIDDEN` 只对 `src/plugin/**` 生效。
  const rels = [
    'apps/emulator-lift/src/host/instr_hook.h',
    'apps/emulator-lift/src/host/instr_hook.cpp',
  ];
  const reported = [];
  for (const rel of rels) {
    for (const hit of forbiddenHits(read(rel), ['quickjs'])) {
      reported.push(`${rel}:${hit.line}: ${hit.token}  ← ${hit.text}`);
    }
  }
  assert.deepEqual(
    reported,
    [],
    '`instr_hook` 是宿主面：⛔ 不许出现 `quickjs`（sink 只能是函数指针 + 纯值；' +
      '第二个 QJS TU / host→ui 依赖都从这里开始）：\n  ' +
      reported.join('\n  '),
  );
  // ★ 反向自检：判据不是恒真 —— 注入一条必须被点名；且**注释**里的同名词不许命中
  //   （头文件里必须能写出"不 include quickjs"这句解释，见 `stripComments` 的口径）。
  assert.equal(forbiddenHits('struct quickjs_ctx;\n', ['quickjs']).length, 1, '注入 `quickjs` 必须被报出来');
  assert.equal(forbiddenHits('// 这里不 include "quickjs.h"\n', ['quickjs']).length, 0, '注释里的 `quickjs` 不许命中');
});

test('⑧ 每个 host→JS 入口都含 `JS_Call(` + `drainPendingJobs(`（且全文件 `JS_Call` 白名单 = 11）', () => {
  // ★ host→JS 的入口清单 = `renderFrame()` / `call()` / `runInstrHits()` / 经典 `render()`。
  //   （S2a 复审 F6：注释原来写"经典 render 见下面 ④"，而 ④ 是 `src/plugin/**` 的 include 禁令，
  //   与 render 无关 ⇒ 经典 render 的 drain 当时**没有守卫**，删掉是静默回归。）
  //   **每个入口都必须 drain**：漏一次 ⇒ continuation 落到下一个入口才跑（静默语义漂，见
  //   `plugin/drain-per-entry` 的两个方向）。
  //   ★ S2c：一次指令点派发 = 一个入口（`runInstrHits`；取代 S2a 的 `runHookEntry` —— 后者是
  //     "每 handle 一个入口"，链需要"这批命中就是全部"⇒ 批量 sink + 一个入口）。
  // ★ 诚实边界（与 `input-plan-shape` 同口径）：这是**源码谓词** —— 把 `JS_Call` 藏进 helper 能绕过。
  //   补它的是行为用例（`drain-per-entry` 证明"当前入口跑完"）；谓词只负责"下一个入口忘了写
  //   drain / 新入口没登记时**当场**红"。
  const rel = 'apps/emulator-lift/src/ui/script_quickjs.cpp';
  const lines = read(rel).split('\n');
  // 花括号配对（跳过 `//` 行注释；本文件没有"字符串里含花括号"的函数签名形态）。
  const blockRange = (startIndex) => {
    let depth = 0;
    let opened = false;
    for (let i = startIndex; i < lines.length; i += 1) {
      const code = lines[i].split('//')[0];
      for (const ch of code) {
        if (ch === '{') {
          depth += 1;
          opened = true;
        } else if (ch === '}') {
          depth -= 1;
          if (opened && depth === 0) return [startIndex, i];
        }
      }
    }
    return null;
  };
  // ★ 两个同名 `bool render(...)`（经典 `QuickJsScript` 与插件 `QuickJsPluginScript` 的转发）：
  //   `findIndex` 取**第一个** = 经典那份（在 `class QuickJsPluginScript` 之前）；下面用
  //   `pluginClassAt` 把这条前提写成断言（否则将来挪动顺序会静默守到一个没有 JS 的转发函数）。
  const pluginClassAt = lines.findIndex((line) => line.includes('class QuickJsPluginScript'));
  assert.ok(pluginClassAt > 0, '找不到 `class QuickJsPluginScript`（本守卫会静默变瞎）');
  const entries = [
    { name: 'renderFrame', re: /^\s*bool renderFrame\(UiBuilder& builder,.*\{\s*$/ },
    { name: 'call', re: /^\s*bool call\(PluginCallHost& host,/ },
    { name: 'runInstrHits', re: /^void runInstrHits\(Impl& impl, const lift::InstrHit\* hits,.*\{\s*$/ },
    {
      name: 'classic-render',
      re: /^\s*bool render\(UiBuilder& builder, const UiFrameReadings& readings, std::string\* err\) override \{\s*$/,
    },
  ];
  const missing = [];
  for (const entry of entries) {
    const start = lines.findIndex((line) => entry.re.test(line));
    assert.ok(start >= 0, `找不到 ${entry.name} 的函数定义（改名 / 搬走 ⇒ 本守卫会静默变瞎）`);
    if (entry.name === 'classic-render') {
      assert.ok(
        start < pluginClassAt,
        `⑧ 选中的 render 不是经典 \`QuickJsScript::render\`（行 ${start + 1}，插件类在行 ${pluginClassAt + 1}）`,
      );
    }
    const range = blockRange(start);
    assert.ok(range !== null, `${entry.name} 的花括号没配对上`);
    const body = lines.slice(range[0], range[1] + 1).join('\n');
    if (!body.includes('JS_Call(')) missing.push(`${entry.name}: 没有 JS_Call(`);
    if (!body.includes('drainPendingJobs(')) missing.push(`${entry.name}: 没有 drainPendingJobs(`);
  }
  assert.deepEqual(
    missing,
    [],
    'host→JS 入口缺少 `JS_Call` / `drainPendingJobs`（漏 drain = continuation 落到下一个入口）：\n  ' +
      missing.join('\n  '),
  );

  // ★ 全文件 `JS_Call(` 白名单：**11 处** = 4 个入口（`runInstrHits` 的链调用）+ 2 个宿主值构造
  //   （`Object.assign` 造 ctx / 造错误对象）+ 4 个 S2b/P0 异步面
  //   （`ctx.task` 调用户函数 / `once` 的 resolve / `once` 的 reject / `delay` 的 resolve）+ 1 个 v1 步
  //   （`runHookStepV1`：`handle.onTick` 的被动调用，S2c 从旧 `runHookEntry` 抽出来的）。
  //   新增一处必须来这里登记（否则"入口"会悄悄多一个）。
  const calls = [];
  for (let i = 0; i < lines.length; i += 1) {
    if (lines[i].includes('JS_Call(')) calls.push({ line: i + 1, text: lines[i].trim() });
  }
  const signatures = calls.map((c) => {
    if (c.text.includes('impl.render.raw(), JS_UNDEFINED, 0, nullptr')) return 'classic-render';
    if (c.text.includes('assign.raw()')) return 'object-assign';
    if (c.text.includes('reg.render.raw(), JS_UNDEFINED, 1, argv')) return 'plugin-renderFrame';
    if (c.text.includes('fn.raw(), JS_UNDEFINED, 2, argv')) return 'runInstrHits';
    if (c.text.includes('fn.raw(), JS_UNDEFINED, argc, argv')) return 'call';
    // ★ v2 的 `start` 是单参数入口（`call(host, fn, budget, err)`）⇒ 也是 `fn.raw(), … 1, argv`。
    if (c.text.includes('fn.raw(), JS_UNDEFINED, 1, argv')) return 'call';
    if (c.text.includes('ctor.raw()')) return 'error-object';
    if (c.text.includes('fn.raw(), JS_UNDEFINED, argc, argv')) return 'call';
    if (c.text.includes('argv[0], JS_UNDEFINED, 1, args')) return 'task-invoke';
    if (c.text.includes('entry->second.resolve.raw(), JS_UNDEFINED, 1, args')) return 'once-resolve';
    // ★ P0：`ctx.delay` 的 resolve（`runDelayDue`；注意必须排在 `once-resolve` 之后 ——
    //   后者的 `entry->second.resolve.raw()` 也包含 `resolve.raw()`）。
    if (c.text.includes('resolve.raw(), JS_UNDEFINED, 1, args')) return 'delay-resolve';
    if (c.text.includes('reject, JS_UNDEFINED, 1, args')) return 'once-reject';
    return `unregistered@${c.line}: ${c.text}`;
  });
  assert.deepEqual(
    signatures.sort(),
    [
      'call',
      'classic-render',
      'delay-resolve',
      'delay-resolve',
      'error-object',
      'once-reject',
      'once-resolve',
      'plugin-renderFrame',
      'runInstrHits',
      'task-invoke',
    ],
    '`JS_Call(` 的出现点与白名单不符（新增入口 / 宿主值构造必须来登记）：\n  ' +
      calls.map((c, i) => `${c.line}: ${signatures[i]}  ← ${c.text}`).join('\n  '),
  );
});

test('⑥ 覆盖检查：`src/plugin/` 下**每个** .cpp/.h 都在白名单里（新增文件不许悄悄漏掉）', () => {
  // ★ 为什么需要它（C2a 复审第二轮 F4-R1）：② 的判据是"白名单里的文件 0 命中禁用词" ——
  //   它**天然扫不到没被列进来的文件**。⇒ 新加一个 `src/plugin/xxx.cpp`（顺手 include 了
  //   `quickjs.h` / 调了 `input::`）时，② 仍然全绿，而 §6 行 11/22 已经破了。
  //   ⛔ 这条**不是**把判据改成"扫目录"：逐文件读 + 禁用词仍是 ②/④；这里只做**覆盖**。
  const PLUGIN_DIR = new URL('apps/emulator-lift/src/plugin/', ROOT);
  assert.ok(fs.existsSync(PLUGIN_DIR), '`src/plugin/` 不存在（路径被搬走了？本守卫会因此静默变瞎）');
  const onDisk = fs
    .readdirSync(PLUGIN_DIR, { withFileTypes: true })
    .filter((entry) => entry.isFile() && /\.(cpp|h)$/.test(entry.name))
    .map((entry) => `apps/emulator-lift/src/plugin/${entry.name}`)
    .sort();
  // ★ 反"扫空集合"：目录里本来就有这几个 TU（C2a 落地）。为空 ⇒ 路径/扩展名写错，不是"没有漏"。
  assert.ok(onDisk.length >= 3, `\`src/plugin/\` 只扫到 ${onDisk.length} 个源文件（扩展名/路径写错了？）`);
  const listed = new Set(CORE_FILES);
  const missing = onDisk.filter((rel) => !listed.has(rel));
  assert.deepEqual(
    missing,
    [],
    '`src/plugin/` 下有文件**没进** `CORE_FILES` ⇒ ②/④（禁用词）扫不到它，§6 行 11/22 静默失守：\n  ' +
      missing.join('\n  '),
  );
  // ★ 反向自检：覆盖判据本身不是恒真 —— 往"磁盘清单"里塞一个没登记的路径必须被点名。
  const probe = [...onDisk, 'apps/emulator-lift/src/plugin/not-listed.cpp'].filter((rel) => !listed.has(rel));
  assert.deepEqual(probe, ['apps/emulator-lift/src/plugin/not-listed.cpp'], '覆盖判据恒真（注入的未登记文件没被点名）');
  // ★ 2026-11-25（复审 minor 10）：`src/plugin/` 之外的**插件值类型头**也逐文件点名
  //   （⛔ 不扫整个 `src/`：那里有 shim / 解码等本单之外的邻居）。
  const EXTRA_CORE_FILES = [
    'apps/emulator-lift/src/ui/appdata.h',
    'apps/emulator-lift/src/ui/config.h',
  ];
  const missingExtra = EXTRA_CORE_FILES.filter((rel) => !listed.has(rel));
  assert.deepEqual(
    missingExtra,
    [],
    '`src/ui/{appdata,config}.h` 没进 `CORE_FILES` ⇒ ②/④ 的禁用词扫不到它们：\n  ' +
      missingExtra.join('\n  '),
  );
});
