/** @env pure @kind gate @why AOT 产品臂的块边界重新长出宿主事件泵 / 定时器协作式触发（`pumpHostEvents` / `fireDueTimer` 等）—— 关窗 / ESC / OS 输入与定时器回调的执行模型会静默退回"每 4096 条 guest 指令一次"，而 AOT 产品臂没有运行期门禁能发现它 */
/**
 * `apps/emulator-lift/src/aot/aot_run.cpp` 的**源码形态守卫**（纯文本，不构建、不跑 exe）。
 *
 * ## 为什么需要它
 * 设计 v2 §3.1 / §4.1 把**宿主事件泵**从 AOT 块边界搬到「Present 之后 + 消息读点」：
 * 删掉 `aot_run.cpp` 的 `next_present_check` + `presenter_.pumpHostEvents()` 那一格。
 * 这个删除是**静默的**：
 *   · AOT 产品臂几乎没有默认档端到端 CTest（`aot-arm-shape.test.mjs` 文件头已点明）；
 *   · 把泵加回去**不会让任何现有用例变红**（它只会让窗口更"勤快"地响应，读数反而更好看）；
 *   · 而它一旦回来，"关窗上界 = 下一次 Present / 消息读点"这条**已文档化的行为**就被推翻，
 *     且没有任何运行期信号。
 * ⇒ 用一条**源码形状**守卫钉住"这块代码不存在"。
 *
 * ## 它守什么 / 守不了什么（诚实边界）
 * ① 只扫**一个文件**：`src/aot/aot_run.cpp`。⛔ 不声称"全树没有边界泵"。
 *    （历史：`Machine::run` 的块边界泵当年**有意保留**在退役解释器夹具里、`present-window` P3 依赖它 ——
 *    解释器已于 P0b 批次 4（2026-12-10）连同 `machine.cpp` 删除 ⇒ 那一处**不存在了**；
 *    本守卫的扫描面仍只有 `aot_run.cpp`。）
 * ② 禁用词 = 宿主事件泵的两个词 + 设计 v2 §3.1 的定时器块词表：
 *    `pumpHostEvents` / `next_present_check` / `fireDueTimer` / `kTimerCallbackReturnEa` /
 *    `timer_due_hint` / `next_timer_check` / `earliestTimerDue` / `pumpTimers`。
 *    定时器词在 P5 之后与事件泵同档：**AOT 块边界不许再有定时器语义**（服务已在 P4 接管）。
 *    （历史：`Machine` 的旧协作式路径 `machine.cpp` 当年保留、不在本守卫的扫描面里；
 *    它已随 P0b 批次 4 删除 ⇒ 今天这条脚注没有对象了。）
 * ③ 先 `stripComments` 再扫：文件头与段注释**必须**能写"块边界不再泵宿主事件 / 不再触发定时器"
 *    （不剥注释就会假红）。字符串字面量**保留**（"代码"包括日志文案里的词）。
 * ④ 正白名单（`kContinuationEa` / `pumpSeh` / `seh_.busy()` / `kSehDispatchEa` /
 *    `pumpSyntheticEas`）：防"删定时器块时顺手把 ①（续延）/ ③（SEH 派发）一起删了"。
 * ⑤ 第二条断言：`aot_app.cpp（runApp）` 的装配 lambda **必须透传 `wait_ms`**
 *    （防"装了泵但忽略 wait_ms"的静默回退：Peek 会退化成最多阻塞 5 ms）。
 *
 * ## 自探针（防"0 命中是把代码一起剥掉/删光造成的恒真"）
 * 用例 ⑤ 往一份副本注入禁用词 ⇒ **必须命中**；只注入到注释里 ⇒ **不许命中**。
 *
 * ★ 档位：与同族 shape 守卫（`aot-arm-shape` / `aot-token-shape`）一致用 **contract**
 *   （`pnpm test` 就跑到，代价 < 1 s）。设计写的是 toolchain 档 —— 这是对设计措辞的**显式偏离**，
 *   理由只是"同族一致 + 让它在合同档就红"，判据本身没弱。
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const ROOT = new URL('../../', import.meta.url);
const AOT_RUN = new URL('apps/emulator-lift/src/aot/aot_run.cpp', ROOT);
const AOT_APP = new URL('apps/emulator-lift/src/entry/run_app.cpp', ROOT);

function read(url) {
  return fs.readFileSync(url, 'utf8');
}

/**
 * 剥 C++ 注释、**保留字符串 / 字符字面量**（`"//"` 里的 `//` 不是注释）。
 *
 * ★ 模板抄 `tools/test/core-shape.test.mjs` 的 `stripComments`（同一个已踩坑的形状）：
 *   · 剥块注释时**把换行还回去** —— `forbiddenHits` 用 `split('\n')` 报行号，行号漂了定位就没用；
 *   · **C++14 数字分隔符不是字符字面量**（`4'000'000` / `100'000u`）：`'` 的左右都是数字时原样输出。
 *     （本文件被扫的源里就有 `4'000'000` 这类写法 ⇒ 不处理会让奇数个 `'` 把尾部整段当字符串，
 *      连注释一起不剥 ⇒ 方向只会假红，但会误导改守卫的人。）
 */
function stripComments(text) {
  const isDigit = (ch) => ch !== undefined && ch >= '0' && ch <= '9';
  let out = '';
  let i = 0;
  while (i < text.length) {
    const c = text[i];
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

/** 本轮**唯一**的禁用词表：宿主事件泵 + 定时器块（P5 之后两者都归服务 / 宿主控制面）。 */
const FORBIDDEN = [
  'pumpHostEvents',
  'next_present_check',
  'fireDueTimer',
  'kTimerCallbackReturnEa',
  'timer_due_hint',
  'next_timer_check',
  'earliestTimerDue',
  'pumpTimers',
];

/** 必须仍在的正白名单（①/③ 的续延与 SEH 派发；`pumpSyntheticEas` 仍是这两条的唯一泵）。 */
const REQUIRED = [
  'kContinuationEa',
  'pumpSeh',
  'seh_.busy()',
  'kSehDispatchEa',
  'pumpSyntheticEas',
];

/** 在**已剥注释**的代码里找禁用词；返回 `{line, token, text}`。 */
function forbiddenHits(code, tokens = FORBIDDEN) {
  const hits = [];
  const lines = code.split('\n');
  for (let i = 0; i < lines.length; i++) {
    for (const token of tokens) {
      if (lines[i].includes(token)) hits.push({ line: i + 1, token, text: lines[i].trim() });
    }
  }
  return hits;
}

test('① 被扫的源码都在、都非空（改名 / 搬走 ⇒ 不许静默扫空集合）', () => {
  for (const [label, url] of [
    ['aot_run.cpp', AOT_RUN],
    ['aot_app.cpp（runApp）', AOT_APP],
  ]) {
    assert.equal(fs.existsSync(url), true, `${label} 不存在：本守卫会因此扫空集合而恒绿`);
    assert.notEqual(read(url).trim(), '', `${label} 是空文件：本守卫会因此恒绿`);
  }
});

test('aot-boundary-shape/no-host-semantics：AOT 块边界没有宿主事件泵 / 定时器块', () => {
  const code = stripComments(read(AOT_RUN));
  const hits = forbiddenHits(code);
  assert.deepEqual(
    hits.map((h) => `${h.token} @ ${h.line}: ${h.text}`),
    [],
    'AOT 产品臂的块边界又长回了宿主事件泵 / 定时器块（设计 v2 §3.1 / §4.1 已删）：\n  ' +
      '关窗 / ESC / OS 输入会被块边界每 4096 条指令泵一次 ⇒ "上界 = 下一次 Present / 消息读点" 这条行为被推翻；\n' +
      '定时器回调在块边界插入 guest 帧 ⇒ 与 P4 的服务线程双触发。',
  );
});

test('aot-boundary-shape/seam-kept：续延（①） / SEH 派发（③）仍在（删定时器块时不许顺手删）', () => {
  const code = stripComments(read(AOT_RUN));
  const missing = REQUIRED.filter((token) => !code.includes(token));
  assert.deepEqual(
    missing,
    [],
    'AOT 块边界的**非定时器**接缝被顺手删掉了（①续延 / ③SEH 派发）：\n  ' + missing.join('\n  '),
  );
});

test('aot-boundary-shape/pump-wait-ms：aot_app.cpp（runApp）的装配 lambda 透传 wait_ms', () => {
  const code = stripComments(read(AOT_APP));
  assert.equal(
    code.includes('pumpHostEvents(static_cast<int>(wait_ms))'),
    true,
    'aot_app.cpp（runApp）的 `setHostEventPump` 不再透传 wait_ms ⇒ Peek/Wait 的非阻塞泵会退化成阻塞泵 ' +
      '（或装了一个忽略参数的泵）。',
  );
});

test('aot-boundary-shape/self-probe：禁用词在代码里会命中、只在注释里不命中', () => {
  // ★ 探针用**合成文本**，不依赖被扫源当前是红还是绿（否则"No host semantics"红了会连累自探针，
  //   让人以为 stripComments 坏了）。正探针证明"代码里的词会被抓到"，负探针证明"注释会被剥掉"。
  const codeProbe =
    'void probe() { presenter_.pumpHostEvents(); fireDueTimer(r); kTimerCallbackReturnEa; }\n';
  assert.ok(
    forbiddenHits(stripComments(codeProbe)).some((h) => h.token === 'pumpHostEvents'),
    '自探针失败：代码里的禁用词没有命中（stripComments 把代码剥掉了？）',
  );
  assert.ok(
    forbiddenHits(stripComments(codeProbe)).some((h) => h.token === 'fireDueTimer'),
    '自探针失败：定时器块的禁用词没有命中（FORBIDDEN 表没生效？）',
  );
  const commentProbe =
    '// presenter_.pumpHostEvents(); next_present_check; fireDueTimer; timer_due_hint;\n' +
    '/* next_timer_check earliestTimerDue pumpTimers */\n' +
    'int keep = 0;\n';
  assert.equal(
    forbiddenHits(stripComments(commentProbe)).length,
    0,
    '自探针失败：注释里的禁用词被当成代码（stripComments 没剥注释）',
  );
});
