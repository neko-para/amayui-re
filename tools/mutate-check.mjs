#!/usr/bin/env node
/**
 * tools/mutate-check.mjs —— **守卫自检**：改坏一个常量，确认对应守卫**当场红**
 *
 * ## 为什么需要它
 * 本仓的纪律是"守卫要**红得有意义**"。但"写了守卫"和"守卫真的会红"是两件事 ——
 * 一个恒真的断言、一个把 `expected` 抄成 `actual` 的断言，都能"一直绿"。
 * 本工具用**变异测试**把这件事变成可复跑的判据：对每个**关键守卫**施加一处已知的破坏，
 * 要求**指定的守卫文件退出码非 0**（每个守卫一条代表，见 `AGENTS.md` §10 —— ⛔ 不是每个常量一条）。
 * ★ **准备新增条目之前，先读 `MUTATIONS` 上方的大字提示：默认答案是「不加」。**
 *
 * ## 安全口径（★ 动的是工作树里的文件，所以必须能还原）
 * 1. 施加前后都读一遍原文；**原文进内存**，`finally` 里写回（异常路径也还原）。
 * 2. 还原后**再读一遍比对**（不只看长度 —— 比对全文）。
 * 3. 任何一步不符就**立刻中止**并报告，不继续跑下一个变异（避免"半坏的工作树"）。
 * 4. 不联网、不写别的文件、不改旧仓。
 *
 * ## 崩溃安全：预写日志（journal）+ 启动自愈
 * `finally` 只兜得住"进程还能跑"的路径。SIGKILL / 休眠 / 断电会绕过它，把**变异态文件**
 * 留在工作树里 —— 下一次启动毫无察觉，于是"跑绿了"可能是"在变异态上跑绿了"。所以：
 * 1. **动任何文件之前**，把 `{file, before, mutated, guard?}` 原子写进
 *    `.tmp/mutate-check/journal.json`（临时文件 + `rename`；gitignored）。
 * 2. **每次启动**（含 `--list`）先做自愈：盘上是 `before` ⇒ 无需恢复；是 `mutated` ⇒ 写回
 *    `before`；**两者都不是** ⇒ 拒绝运行（退出码 3，保留 journal），因为那可能是别人改的。
 * 3. 带 CTest 守卫信息的条目在恢复后**重建构建目录**（否则 exe 仍是变异版）。
 * 4. `SIGINT` / `SIGTERM` 装同步恢复（把当前已施加的变异写回原文再退出）；`SIGKILL` 靠 journal。
 * 5. 逐条还原并比对通过后条目才从 journal 移除；全部清空时删除 journal。
 * 恢复/判定逻辑抽成导出函数（`recoverMutationJournal` 等），守卫在 `tools/test/mutate-journal.test.mjs`。
 *
 * ## 单测超时（`REQ-01M71B4JXCGWR3MV1HNB6T8D05`）
 * CTest 守卫会再起被守的可执行；某条变异把它挂死时（实测：无锁并发改 `std::map` ⇒ 空链表成环、烧满
 * 20+ 分钟），没有超时就会**卡住整轮自检**。所以每条 CTest 守卫都有**单测超时**：
 * 1. 超时 ⇒ 收掉 `ctest` 与它起的可执行组成的**进程树**（Windows `taskkill /T /F`，POSIX 进程组），
 *    记「**不可判定（超时）**」并**继续下一条**；
 * 2. 超时**不是**「✅ 守卫红了」——后者是"变异被抓住"的机械证据，超时什么也没证明（⛔ 不许混）；
 * 3. 超时后照样执行**还原 + 全文比对**（`finally` 里，与其它分支同一条路径）；
 * 4. 超时值按守卫名分层（缺省：普通 120 s；名字含 `assets` / `external` 段 600 s），
 *    `--ctest-timeout <秒>` 全局覆盖；规则同时写在 `--help` 与 `defaultCtestTimeoutSec`。
 * ⇒ 四态：**红** / **绿** / **不可判定(超时)** / **不可判定(其它：构建失败 / 构建目录未配置 / skip)**；
 *   汇总行**分开计数**，有超时 ⇒ 退出码 **5**（⛔ 不许让 exit 0 把它盖过去）。
 * 判据抽成导出函数（`runTimedCommand` / `runMutationEntry`），守卫在
 * `tools/test/mutate-timeout.test.mjs`。
 *
 * 用法：`pnpm test:mutation`（也可 `node tools/mutate-check.mjs --list` 只看变异清单 ——
 * 它同时做**静态存在性检查**：① 每条 `from` 是不是还在源文件里；② 每条 `buildTarget` 是否**等于**
 * `add_test(NAME <x> COMMAND <y> …)` 推出的可执行 target（权威来源是 CMakeLists，⛔ 不手工维护第二张表）；
 * ③ 该 CTest 若 spawn 了**别的产品 exe**（`$<TARGET_FILE:z>`，z ≠ buildTarget），同一 CMakeLists 必须有
 * `add_dependencies(buildTarget z)`（否则产品 exe 停在变异前 ⇒ 那条变异**假绿**）。
 * 判据抽成导出函数 `staticManifestCheck` / `ctestCommandTarget` / `ctestSpawnedTargets` /
 * `addDependencyTargets`，守卫在 `tools/test/mutate-static.test.mjs`；清单过期的根因见那里的注释）。
 */
import fs from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

// ★ 用户体验锁（`--user-run`）的唯一判据（读锁 + 命令行兜底都在这一个模块里）。
//   ⛔ 不在这里复制一份读锁逻辑（两份判据必然分叉）。

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

// ★ CTest 类守卫：行为断言在 `apps/emulator-cxx` 的 CTest 里，`node --test` 跑不了它。
//   这类条目必须**先重建再跑**（判据在 exe 里）；还原源文件之后也必须重建成基线，
//   否则下一次 `ctest` 会假红（源文件已还原、二进制里还留着变异）。
const CTEST_BUILD_DIR = 'apps/emulator-cxx/out';
const ctestStdio = (logFd) => (logFd === null ? 'ignore' : ['ignore', logFd, logFd]);

/* ───────────── 单测超时：缺省分层 + 带进程树收尾的同步命令执行 ───────────── */

/**
 * CTest 单测超时的**缺省分层**（秒）。
 * ★ 为什么不是"一个常数拍死全部"：CTest 单条通常 < 30 s，但 `assets` / `external` 档要读 LFS 资产 /
 *   真机安装，几分钟是正常的 —— 用普通档的常数会把它们冤枉成"超时"（= 不可判定），
 *   而用它们的常数会让普通守卫挂死时白等十几分钟。规则（与 `--help` 一致）：
 *   守卫名里出现**独立的** `assets` / `external` 段（`assets-*` / `*-assets` / `external/...`）
 *   ⇒ 用 `assets` 档；其余 ⇒ `normal`。`--ctest-timeout <秒>` 全局覆盖。
 */
export const CTEST_TIMEOUT_SEC = { normal: 120, assets: 600 };

/** 守卫名 → 超时档（`normal` / `assets`）；判据只看名字里的独立段，⛔ 不做子串匹配。 */
export function ctestTimeoutTier(name) {
  return /(^|[-_/])(assets|external)([-_/]|$)/i.test(String(name)) ? 'assets' : 'normal';
}

/** 守卫名 → 缺省单测超时（秒）。 */
export function defaultCtestTimeoutSec(name) {
  return CTEST_TIMEOUT_SEC[ctestTimeoutTier(name)];
}

/** 进程还在不在（Windows 上 `signal 0` 走 OpenProcess；ESRCH = 已退出）。 */
function isProcessAlive(pid) {
  if (!pid) return false;
  try {
    process.kill(pid, 0);
    return true;
  } catch (err) {
    return err.code === 'EPERM'; // 存在但没权限：仍算"在"
  }
}

/**
 * 收掉 `pid` 及其**整棵子树**。
 * ★ 为什么不能只杀 `ctest`：`ctest` 只是壳，被守的可执行是它的子进程；Windows 的
 *   `TerminateProcess` / POSIX 的 `kill(pid)` 都只碰直接子进程 ⇒ 可执行会变成孤儿继续烧 CPU
 *   （实测症状：`ctest` 死了、`lift-guest-token.exe` 还在跑）。
 *   ⇒ Windows 用 `taskkill /PID <pid> /T /F`（`/T` = 整棵树）；POSIX 上子进程以
 *   `detached: true` 起成**独立进程组**，杀 `-pid`（组）。
 */
function killProcessTree(pid) {
  if (!pid) return false;
  if (process.platform === 'win32') {
    const r = spawnSync('taskkill', ['/PID', String(pid), '/T', '/F'], { stdio: 'ignore', windowsHide: true });
    return !r.error && (r.status === 0 || r.status === 128);
  }
  try {
    process.kill(-pid, 'SIGKILL');
    return true;
  } catch {
    try {
      process.kill(pid, 'SIGKILL');
      return true;
    } catch {
      return false;
    }
  }
}

/**
 * 退出码落盘用的 wrapper：`node -e <它> <command> <args...>`（`-e` 下 `argv[1]` 就是第一个参数）。
 *
 * ★ 为什么是 `spawn` 而不是 `spawnSync`（复审裁决）：wrapper 必须把**真命令的 pid** 记下来 ——
 *   Windows 上 `taskkill /T /F` 是靠**父进程枚举子进程**收树的，wrapper 一死就再也枚举不到
 *   `ctest` / 被守的可执行（= 孤儿）。`spawnSync` 的返回对象**有** `pid`，但它**只在子进程退出后才返回**
 *   ⇒ pid 到手时子进程已经没了、`gone` 分支用不上；所以必须 `spawn` + `exit` 事件（pid 在跑的时候就拿得到）。
 *   语义不变：仍然是"先写退出码文件，再 `process.exit`"。
 */
const TIMED_WRAPPER = `
const { spawn } = require('node:child_process');
const fs = require('node:fs');
const out = process.env.AMAYUI_MUTATE_EXIT_FILE;
const childFile = process.env.AMAYUI_MUTATE_CHILD_FILE;
const cmd = process.argv[1];
const args = process.argv.slice(2);
const writeOut = (code) => {
  if (!out) return;
  try { fs.writeFileSync(out, String(code)); } catch { /* 写不进去就只剩 126 兜底 */ }
};
let child;
try {
  child = spawn(cmd, args, { stdio: 'inherit' });
} catch (err) {
  writeOut(126);
  process.exit(126);
}
// ★ 记下真命令的 pid：wrapper 死了之后，父进程只能靠这个文件找到这棵树。
//   ⛔ 写失败不影响主路径（它只用于"wrapper 崩了"那条兜底分支）。
if (childFile && child.pid) {
  try { fs.writeFileSync(childFile, String(child.pid)); } catch { /* 兜底用，失败不致命 */ }
}
let exited = false;
child.on('error', () => {
  if (exited) return;
  exited = true;
  writeOut(126);
  process.exit(126);
});
child.on('exit', (code) => {
  if (exited) return;
  exited = true;
  const c = typeof code === 'number' ? code : 125;
  writeOut(c);
  process.exit(c);
});
`;

/**
 * 读 wrapper 记下的**真命令** pid（`AMAYUI_MUTATE_CHILD_FILE`）。
 * 只有 `gone`（wrapper 在写出退出码之前就没了）分支在 **Windows** 上用它：那边 `taskkill /T`
 * 靠父进程枚举子进程，wrapper 一死就枚举不出被收养的 `ctest` / 被守的可执行。
 * @returns {number|null} 读不到 / 内容非法 ⇒ `null`
 */
function readRecordedChildPid(file) {
  try {
    const pid = Number.parseInt(fs.readFileSync(file, 'utf8').trim(), 10);
    return Number.isInteger(pid) && pid > 0 ? pid : null;
  } catch {
    return null;
  }
}

let timedCommandSeq = 0;

/**
 * 当前**在飞**的 wrapper pid（spawn 成功后置、`finally` 清）。
 * ★ 只给 `restoreOnSignal()` 用：等待循环改 async 之后，SIGINT / SIGTERM **真的会**在 `await` 期间派发
 *   （旧的 `Atomics.wait` 把它整整挡住），而它会 `process.exit` —— 不先把在飞的 wrapper 树收掉，
 *   `ctest` 与被守的可执行就变成孤儿继续烧 CPU。
 */
let activeTimedPid = null;

/**
 * `gone` 出口（wrapper 在写出退出码**之前**就结束）的 error 上带的**稳定标记**。
 * ★ 为什么要有它（`REQ-01M78A0Z5G7P7CGYRXPFEBJKCA`）：区分「wrapper 崩了」与「真超时」必须是
 *   **结构性**判据 —— 看 `runTimedCommand` 走的是哪个出口（带本标记的 `{error}` vs `{timedOut:true}`），
 *   ⛔ 不是看墙钟：机器被编译压住时"发现它没了之后立刻返回"也会超过任何固定阈值 ⇒ 假红。
 *   守卫 `tools/test/mutate-timeout.test.mjs` 的 d) 断言「`timedOut !== true` + error 带本标记」。
 */
export const WRAPPER_GONE_TAG = '[wrapper-gone]';

/**
 * 跑一条命令（**async**），带**单测超时**与**进程树收尾**。
 *
 * 为什么要一层 `node -e` wrapper（而不是 `spawnSync({timeout})`）：`spawnSync` 的 `timeout` 到点只
 * `TerminateProcess` 直接子进程（= `ctest`），被守的可执行变孤儿继续烧 CPU；而我们需要在**根进程还
 * 活着时**执行 `taskkill /T`（父子链还在）。wrapper 的职责有三条：
 * ① 用 `spawn` 等 `cmd` 结束；② 把退出码写进文件（父进程轮询，拿不到子进程的 `exitCode`）；
 * ③ 把 `cmd` 的 pid 记进 `AMAYUI_MUTATE_CHILD_FILE`（`gone` 分支在 Windows 上只能靠它找树）。
 *
 * ★ 为什么是 **async**（`REQ-01M71YHT35RMW1XA6CCSNT4RNM`）：等待循环原先用 `sleepSync`（`Atomics.wait`）
 *   阻塞事件循环 ⇒ libuv 的 `waitpid` 永远跑不到 ⇒ 根进程停在 **zombie**，而 POSIX 的
 *   `process.kill(pid, 0)` 对 zombie **仍然成功** ⇒ "等它消失"等的是一个永远收不到的尸体
 *   （实测：超时白等满 5 s、正常结束白等 2 s、wrapper 崩了还被误报成"超时"）。
 *   改成 `await sleep(…)` 后事件循环每一轮都能收尸，"根真的没了"才成为真判据。
 *
 * @param {string} command
 * @param {string[]} args
 * @param {{cwd?:string, logFd?:number|null, timeoutSec?:number, root?:string, env?:object}} [opts]
 * @returns {Promise<{status:number}|{timedOut:true, timeoutSec:number, treeKilled:boolean, elapsedMs:number}|{error:Error}>}
 *   ★ `gone`（wrapper 没写退出码就没了）的 `{error}` 的 message **以 `WRAPPER_GONE_TAG` 开头** ——
 *     这是"崩了 ≠ 超时"的**结构性**判别式（⛔ 别用耗时判）。
 */
export async function runTimedCommand(command, args, opts = {}) {
  const root = opts.root ?? ROOT;
  const timeoutSec = opts.timeoutSec ?? CTEST_TIMEOUT_SEC.normal;
  const dir = path.join(root, '.tmp', 'mutate-check');
  fs.mkdirSync(dir, { recursive: true });
  const statusFile = path.join(
    dir,
    `.exit-${process.pid}-${++timedCommandSeq}-${Math.random().toString(36).slice(2, 10)}`,
  );
  // ★ wrapper 会把**真命令**的 pid 写进它（见 `TIMED_WRAPPER`）：`gone` 分支在 Windows 上要靠它收树。
  const childFile = `${statusFile}.child`;
  const stdio = opts.logFd == null ? 'ignore' : ['ignore', opts.logFd, opts.logFd];
  let child;
  try {
    child = spawn(process.execPath, ['-e', TIMED_WRAPPER, command, ...args], {
      cwd: opts.cwd ?? ROOT,
      env: {
        ...process.env,
        ...(opts.env ?? {}),
        AMAYUI_MUTATE_EXIT_FILE: statusFile,
        AMAYUI_MUTATE_CHILD_FILE: childFile,
      },
      stdio,
      windowsHide: true,
      // POSIX：自成进程组 ⇒ 超时可以整组收掉（Windows 走 taskkill /T）
      detached: process.platform !== 'win32',
    });
  } catch (err) {
    return { error: err };
  }
  // spawn 的失败是**异步**的（'error' 事件）；不挂监听器会变成未捕获异常。挂上并靠 pid 判早期失败。
  child.on('error', () => {});
  if (!child.pid) return { error: new Error(`spawn 失败：${command}`) };
  // ★ 在飞期间登记：`restoreOnSignal()` 会在 `process.exit` 之前把这一棵树收掉（见 `activeTimedPid`）。
  activeTimedPid = child.pid;
  try {
    const timeoutMs = Math.max(1, Math.round(timeoutSec * 1000));
    const started = Date.now();
    let done = false; // wrapper 写出了退出码
    let gone = false; // wrapper 没了却没写退出码（崩了）
    let timedOut = false;
    while (!done && !gone && !timedOut) {
      if (fs.existsSync(statusFile)) {
        done = true;
        break;
      }
      if (Date.now() - started >= timeoutMs) {
        timedOut = true;
        break;
      }
      // ★ 顺序很重要：先看退出码文件、再看进程存活 —— wrapper 先写文件后退出，反过来会误判成"崩了"
      if (!isProcessAlive(child.pid)) {
        gone = true;
        break;
      }
      // ★ 必须 `await`（⛔ 不是 `sleepSync`）：阻塞事件循环 ⇒ libuv 收不了尸 ⇒ zombie 的 `kill(pid,0)`
      //   仍然成功 ⇒ "等它消失"等的是永远收不到的东西（见函数头注释）。
      await sleep(25);
    }

    let treeKilled = false;
    if (timedOut) {
      treeKilled = killProcessTree(child.pid);
      // 等根进程真的消失（最多 5 s）：下一次重建 / restore 要独占构建目录里的文件
      const deadline = Date.now() + 5000;
      while (Date.now() < deadline && isProcessAlive(child.pid)) await sleep(25);
    } else if (done) {
      // 正常结束时也短暂等它退出：避免紧接着的重建撞上还没释放句柄的进程（Windows 文件占用）
      const deadline = Date.now() + 2000;
      while (Date.now() < deadline && isProcessAlive(child.pid)) await sleep(10);
    } else {
      // ★ `gone`（wrapper 在写出退出码之前就没了：崩 / 被外人杀）也必须**收树**。
      //   旧实现靠"这条分支在 POSIX 上走不到、最终走 timedOut ⇒ 上面那个 `killProcessTree`"兜住；
      //   改 async 之后它 ~25–50 ms 就会返回 `{error}` ⇒ 不在这里补一刀，ctest 与被守的可执行
      //   就被 launchd/init 收养成孤儿继续烧 CPU。
      //   实测：根（group leader）即使已被收尸，`kill(-pgid)` 仍有效 ⇒ 组里的孙进程 300 ms 内死。
      treeKilled = killProcessTree(child.pid);
      // ★ **Windows 必须再收一次**（复审裁决）：那边 `taskkill /T /F /PID <pid>` 靠**枚举 `pid` 的子进程**
      //   找整棵树，而 wrapper 已经死了 ⇒ 枚举不到被收养的 `ctest` / 被守的可执行 ⇒ 上面那一刀只会
      //   "找不到 pid"，孤儿照留。⇒ 拿 wrapper 自己记下的**真命令 pid** 再收一次（`ctest` 还活着时，
      //   `taskkill /T` 能枚举到它自己的孩子）。
      //   ⚠ pid 复用（残余风险）：只在 `recordedPid` **此刻还活着**时才动手，窗口 = wrapper 死亡 →
      //   本分支（`await sleep(25)` 的量级，毫秒级）；pid 文件名带 `-<pid>-<seq>-<random>` ⇒ 不会读到
      //   别次运行的记录。即便如此，"pid 刚好被复用成另一个无关进程"是理论上的误杀面。
      //   ★ **POSIX 不走这条**：进程组（`kill(-pgid)`）在组长被收尸后仍然有效，不必猜 pid（杜绝误杀）。
      if (process.platform === 'win32') {
        const recordedPid = readRecordedChildPid(childFile);
        if (recordedPid && recordedPid !== child.pid && isProcessAlive(recordedPid)) {
          treeKilled = killProcessTree(recordedPid) || treeKilled;
        }
      }
    }

    if (timedOut) {
      return { timedOut: true, timeoutSec, treeKilled, elapsedMs: Date.now() - started };
    }
    if (done) {
      const text = fs.readFileSync(statusFile, 'utf8').trim();
      const status = Number.parseInt(text, 10);
      return Number.isInteger(status)
        ? { status }
        : { error: new Error(`退出码文件内容非法：${JSON.stringify(text)}`) };
    }
    return { error: new Error(`${WRAPPER_GONE_TAG} 子进程在写出退出码之前就结束了（${command}）`) };
  } finally {
    activeTimedPid = null;
    fs.rmSync(statusFile, { force: true });
    fs.rmSync(childFile, { force: true });
  }
}

/** 让事件循环转一次（libuv 才收得到尸）；⚠ 只有 `buildCtestTargets` 的重试退避还用它 */
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/** 同步睡 `ms`（`Atomics.wait`）。★ 只留给 `buildCtestTargets` 的**重试退避** —— 它不需要收尸，
 *  而且那里是纯同步的 `spawnSync` 序列；⛔ 别把它再用回"等子进程消失"（那等于等一个收不到的 zombie）。 */
function sleepSync(ms) {
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
}

/**
 * `cmake --build` 的 argv（**唯一**一处构造它 ⇒ 单测只需断言这一个纯函数）。
 *
 * ★ `target`（条目字段 `buildTarget`）= **只重建守卫生效的那个 target**。
 *   为什么需要它：本仓的 `emulator-lift-runtime` 是**静态库** ⇒ 链进每一个 exe；只改一个 TU
 *   也会把 15 MB 的 `emulator-lift-aot.exe` 重链一遍（实测单条变异 12 min，其中编译只占几秒）。
 *   带 `--target` 之后单条变异只编 1 个 TU + 链 1 个小 exe。
 *   ⚠ 代价：**其它 exe 会停在变异版** ⇒ 一轮结束时必须全量重建回基线（`finalizeBuildDirs`）。
 * @param {string} buildDir
 * @param {string|null|undefined} target
 * @returns {string[]}
 */
export function cmakeBuildArgs(buildDir, target) {
  const args = ['--build', buildDir];
  if (target) args.push('--target', String(target));
  return args;
}

/**
 * 重建构建目录。
 *
 * ★ 为什么要**重试**（实测，2026-11-08）：Windows 上同一个 exe 在几秒内被链接两次时，
 *   `lld-link` 偶尔会因为**别人还开着刚写出的 exe**（实时防护扫描 / `vcpkg z-applocal`
 *   后处理 / 上一个刚跑完的测试进程还没完全释放句柄）而失败，报
 *   `The process cannot access the file because it is being used by another process.`。
 *   症状是**抖动**：同一份源文件、同一条命令，手工跑绿、在 harness 里跑红，而且红在不同 target 上
 *   （实测 `lift-gpu-mapping.exe` / `lift-*` 轮换）。CTest 类条目一轮里要构建 3 次
 *   （基线 / 变异 / 还原），撞上的概率更高 —— 而"构建抖动"会被读成"守卫没红"或"还原失败"，
 *   那是最糟的误判（前者会被当成假守卫，后者会让整轮中止）。
 *   ⇒ 重试是安全的：构建是幂等的，真编译错误重试也不会变绿（只是慢一点）。
 *   ⛔ 不要用重试掩盖**判据**层面的失败 —— 它只包 `cmake --build`，不包 ctest / node --test。
 *
 * ★ `target`（缺省 null = **全量**）：见 `cmakeBuildArgs`。**收尾那次必须不带它**。
 */
function buildCtestTargets(logFd, buildDir = CTEST_BUILD_DIR, { attempts = 3, delayMs = 800, target = null } = {}) {
  let last = null;
  let prev = null;
  for (let i = 1; i <= attempts; i += 1) {
    last = spawnSync('cmake', cmakeBuildArgs(buildDir, target), { cwd: ROOT, stdio: ctestStdio(logFd) });
    if (!last.error && last.status === 0) {
      if (i > 1) {
        console.error(
          `（重建 ${buildDir}${target ? ` --target ${target}` : ''} 第 ${i} 次才成功；上一次 ${prev?.error ? prev.error.message : `退出码 ${prev?.status}`}，` +
            '按 Windows 文件占用抖动重试）',
        );
      }
      return last;
    }
    prev = last;
    if (i < attempts) sleepSync(delayMs);
  }
  return last;
}

/**
 * 一轮结束时的**全量重建回基线**（每个构建目录一次，⛔ 不带 `--target`）。
 *
 * ★ 为什么必须有（这条比提速更重要）：条目带 `buildTarget` 时，本轮只重建了守卫那一个 target
 *   ⇒ `out/` 里**其它 exe 会停在变异版**。之后谁拿 `out/emulator-lift-aot.exe` 去测墙钟 A/B，
 *   读的就是一个被改坏过的二进制 —— **静默错、没有症状**。
 *   ⇒ 判据不是"尽量重建"，而是"**没回到基线就不许 exit 0**"。
 * ★ 不走这条的只有一种情况：**还原失败**（源文件可能还是变异文）—— 那时全量构建会把变异编进去，
 *   比"exe 陈旧"更糟；那条路由 journal 下次自愈（`recoverMutationJournal`，它自己全量重建）。
 * @param {number|null} logFd
 * @param {string[]} dirs 去重后的构建目录（相对仓库根）
 * @param {{build?: Function}} [opts] 测试注入点（假 build，避免真跑 cmake）
 * @returns {{ok:boolean, dirs:string[], failedDir?:string, why?:string}}
 */
export function finalizeBuildDirs(logFd, dirs, opts = {}) {
  const root = opts.root ?? ROOT;
  const build = opts.build ?? buildCtestTargets;
  const done = [];
  for (const dir of dirs) {
    // 没配置过的目录不重建（那是"本机跑不了"，由条目自己记"无法判定"）
    if (!fs.existsSync(path.join(root, dir, 'CMakeCache.txt'))) continue;
    const r = build(logFd, dir, {});  // ★ 空 opts ⇒ 全量，⛔ 不传 target
    if (r?.error || r?.status !== 0) {
      return {
        ok: false,
        dirs: done,
        failedDir: dir,
        why: r?.error ? r.error.message : `退出码 ${r?.status}`,
      };
    }
    done.push(dir);
  }
  return { ok: true, dirs: done };
}


/**
 * 只跑**一条** CTest（不构建），带**单测超时**。
 * 抽出来是为了"还原后复验基线"与"变异后跑守卫"走同一份超时逻辑（⛔ 不许一处有一处没有）。
 * ★ async 是因为 `runTimedCommand` 的等待循环必须让事件循环转（见那边注释）。
 * @returns {Promise<{status:number}|{timedOut:true, timeoutSec:number, unavailable:string, reason:'timeout'}|{unavailable:string, reason:string}>}
 */
async function runCtestOnce(name, logFd, buildDir, opts = {}) {
  const timeoutSec = opts.timeoutSec ?? defaultCtestTimeoutSec(name);
  // ★ `-V` 是**必须**的：`SKIP_RETURN_CODE 77` 让 CTest 把该用例记成 Skipped 且 `ctest` 自身退出码
  //   **仍是 0**，而 `--output-on-failure` **不打印**跳过行 ⇒ 不读日志就无法把"这台机器没 GPU"
  //   与"守卫没抓住"分开。`-V` 让日志里出现 `***Skipped`（第四态，见文件头 `:38`）。
  const args = opts.args ?? ['--test-dir', buildDir, '-R', `^${name}$`, '--output-on-failure', '-V'];
  const r = await runTimedCommand(opts.command ?? 'ctest', args, {
    cwd: opts.cwd ?? ROOT,
    logFd,
    timeoutSec,
    root: opts.root ?? ROOT,
    env: opts.env,
  });
  if (r.error) return { unavailable: `ctest 不可用：${r.error.message}`, reason: 'spawn' };
  if (r.timedOut) {
    return {
      timedOut: true,
      timeoutSec,
      reason: 'timeout',
      unavailable: `单测超时 ${timeoutSec}s 未结束（ctest 与被守的可执行组成的进程树已收掉；` +
        `确属慢档就用 \`--ctest-timeout <秒>\` 调大）`,
    };
  }
  return { status: r.status };
}

/**
 * CTest 这一次**是不是被跳过**（四态里的"不可判定(其它)"）。
 *
 * ★ 为什么必须看日志而不只看退出码：`SKIP_RETURN_CODE 77` 让 CTest 把该用例记成 `Skipped`，
 *   而 `ctest` 自身退出码**仍然是 0** ⇒ 只看退出码会把"这台机器没有 GPU / 输入不在场"记成
 *   「❌ 守卫没红」（假红，整档自检坏掉）；反过来若某个配置把 77 透出成退出码，只看退出码又会
 *   记成「✅ 守卫红了」（假绿，更坏）。⇒ 两种都不是"不可判定"。
 * ★ 判据与 baseline / 变异后两处**共用这一份**（⛔ 不许一处有一处没有）。
 * @param {string} logText 该次 `ctest -V` 的输出
 * @param {number|null} code `ctest` 退出码
 */
export function ctestSkippedFromLog(logText, code) {
  return /\*\*\*Skipped/.test(logText) || code === 77;
}

/**
 * 构建 + 跑**一条** CTest。
 * ★ `buildDir` 可按条目覆盖（`apps/emulator-lift/out` 与 `apps/emulator-cxx/out` 是两个独立工程）。
 * ★ `opts` 是**测试注入点**（`tools/test/mutate-timeout.test.mjs` 用假命令验超时，不碰真 C++ 构建）：
 *   `root` / `cwd` / `timeoutSec` / `command` / `args` / `skipBuild` / `build`。
 * @returns {{status:number}|{unavailable:string}|{timedOut:true, timeoutSec:number, unavailable:string}
 *   |Promise<{status:number}|{unavailable:string}|{timedOut:true, timeoutSec:number, unavailable:string}>}
 *   `unavailable` = 本机跑不起来（没配置构建目录 / 没 cmake / 构建失败 / **超时**）。
 *   ★ 构建前的前置检查是**同步**返回，真正跑 CTest 那条路返回 `Promise`（`runCtestOnce` 是 async）
 *     ⇒ 调用方一律 `await`（`await` 非 Promise 值原样返回，两种返回形态都吃）。
 */
export function runCtestGuard(name, logFd, buildDir = CTEST_BUILD_DIR, opts = {}) {
  const root = opts.root ?? ROOT;
  if (!opts.skipBuild) {
    // ★ 先看构建目录有没有**配置过**：没有 CMakeCache.txt 时 `cmake --build` 只会给一句笼统的
    //   "not a build directory"，那不是"守卫没红"，而是"这台机器上跑不了"（原因要写进输出）。
    if (!fs.existsSync(path.join(root, buildDir, 'CMakeCache.txt'))) {
      return {
        unavailable: `构建目录未配置：${buildDir} 里没有 CMakeCache.txt（先 \`cmake --preset windows-x64\`）`,
        reason: 'config',
      };
    }
    // ★ `opts.buildTarget`（条目字段 `buildTarget`）⇒ 只重建守卫生效的那个 target。
    //   ⛔ 缺省 null = 全量（**不改缺省行为**）；一轮结束的收尾由 `finalizeBuildDirs` 全量补齐。
    const target = opts.buildTarget ?? null;
    const build = (opts.build ?? buildCtestTargets)(logFd, buildDir, { target });
    if (build.error) return { unavailable: `cmake 不可用：${build.error.message}`, reason: 'build' };
    if (build.status !== 0) {
      return { unavailable: `构建失败（cmake --build ${buildDir}，退出码 ${build.status}）`, reason: 'build' };
    }
  }
  return runCtestOnce(name, logFd, buildDir, opts);
}

/**
 * 这条变异的**守卫还在不在**（`null` = 在 / 判不了；字符串 = 不存在的原因；
 * `{unverifiable}` = **本机没启用**这个"配置期 opt-in"的守卫 —— 既不是"被删"，也不是"跑了没红"）。
 *
 * ★ 为什么必须有这一步（实测，2026-11-09）：守卫文件被删之后，`node --test <不存在的文件>`
 *   **退出码也是 1**，而本工具把"退出码非 0"记成 `✅ 守卫红了` ⇒ 一条指向已删守卫的变异会被读成
 *   "这条守卫会红"，它其实**什么也没证明**。这正是"变了就是 bug、而且变了是静默的"那一类。
 *   CTest 侧对称：`ctest -R ^无此名$` 是 `No tests were found` + 退出码 0 ⇒ 会记成"守卫没红"，
 *   也把"清单指向已删的注册"说成了"守卫坏了"。
 *   ⇒ 两类都必须**响亮**报成"守卫不存在"，⛔ 不许混进"守红 / 没红 / 无法判定"。
 *   ★ 构建目录没配置时返回 `null`（交给 `runCtestGuard` 的基线检查报"无法判定"）——
 *     没有 `CTestTestfile.cmake` 不等于"这个用例被删了"。
 */
function guardMissing(m) {
  if (!m.guard.startsWith('ctest:')) {
    return fs.existsSync(path.join(ROOT, m.guard)) ? null : `文件不存在：${m.guard}`;
  }
  const name = m.ctest ?? m.guard.slice('ctest:'.length);
  const buildDir = m.buildDir ?? CTEST_BUILD_DIR;
  const file = path.join(ROOT, buildDir, 'CTestTestfile.cmake');
  if (!fs.existsSync(file)) return null; // 没 configure 过 ⇒ 判不了，不是"被删了"
  // ★ 名字的引号形态由 CMake 版本决定：4.x 写 `add_test("name" …)`，部分版本写
  //   `add_test([=[name]=] …)`（还有裸名）。只认一种会在换 CMake 后把"已注册"读成"未注册"
  //   ⇒ 整份清单 34/49 条假红。三种形态都认，名字按整串比较（⛔ 不做子串匹配）。
  const declared = fs
    .readFileSync(file, 'utf8')
    .split(/\r?\n/)
    .some((line) => {
      if (!line.startsWith('add_test(')) return false;
      const bracket = line.match(/^add_test\(\[=\[(.*?)\]=\]/);
      if (bracket && bracket[1] === name) return true;
      const quoted = line.match(/^add_test\("([^"]*)"/);
      if (quoted && quoted[1] === name) return true;
      const bare = line.match(/^add_test\(([^\s")]+)/);
      return !!bare && bare[1] === name;
    });
  if (declared) return null;
  // ★ **配置期 opt-in** 的守卫（`m.optInEnv`，例：注册在 `if(... AND DEFINED ENV{LIFT_STRESS})` 里）：
  //   没设那个 env 时它**本来就不注册** —— 那是"本机没启用"，⛔ 不是"注册被删"。
  //   ⛔ 也不能返 `null` 放它去跑：`ctest -R ^无此名$` 打 `No tests were found!!!` 且**退出码 0**
  //   （实测）⇒ 会被记成 `❌ 守卫没红`，甚至被读成"红了"（假绿）。所以单列一类**不可判定**。
  //   ⛔ 也不把条目从清单里删掉/藏起来：`staticManifestCheck` 仍要逐条验 `from`（否则变异点
  //   会像 2026-11-10 那批 `from` 一样静默过期）。
  if (m.optInEnv && !process.env[m.optInEnv]) {
    return {
      unverifiable:
        `${m.optInEnv} 未设置 ⇒ 该 CTest 是**配置期 opt-in**` +
        `（CMake 的 \`if(... AND DEFINED ENV{${m.optInEnv}})\`），默认 configure 下不注册；` +
        '要验它就设好 env 重新 configure + 构建后再跑本工具',
    };
  }
  return `CTest 未注册：${buildDir}/CTestTestfile.cmake 里没有 add_test([=[${name}]=])`;
}

/* ───────────────── 静态存在性检查（`--list` 就报"清单过期"，不构建、不施加变异） ───────────────── */

/**
 * 去掉 CMake 文本里的 `#` 注释（**只去真注释**：引号 / bracket 实参里的 `#` 原样保留）。
 * ★ 为什么必须去注释：`# add_test(NAME 已删的用例 …)` 那种注释行**不是注册**；
 *   不去掉的话，"注册被删、只剩一行注释"会被读成"还在"，静态检查就成了"清单说了算"。
 * ★ 为什么不用 `split('#')`：`add_test(… "${P}/a#b")` 里的 `#` 是实参的一部分。
 * @param {string} text
 * @returns {string} 与原文字节数相同的文本（注释字符换成空格、换行保留 ⇒ 偏移/行号不失真）
 */
function stripCmakeComments(text) {
  const out = text.split('');
  let i = 0;
  while (i < text.length) {
    const ch = text[i];
    if (ch === '"') {
      i += 1;
      while (i < text.length) {
        if (text[i] === '\\') {
          i += 2;
          continue;
        }
        if (text[i] === '"') {
          i += 1;
          break;
        }
        i += 1;
      }
      continue;
    }
    if (ch === '[') {
      const br = /^\[(=*)\[/.exec(text.slice(i));
      if (br) {
        const close = `]${br[1]}]`;
        const end = text.indexOf(close, i + br[0].length);
        i = end < 0 ? text.length : end + close.length;
        continue;
      }
    }
    if (ch === '#') {
      const nl = text.indexOf('\n', i);
      const stop = nl < 0 ? text.length : nl;
      for (let k = i; k < stop; k += 1) out[k] = ' ';
      i = stop;
      continue;
    }
    i += 1;
  }
  return out.join('');
}

/**
 * 把 CMake 文本里每个 `<callName>(…)` 的**括号内文本**切出来（`add_test` / `add_dependencies` 共用）。
 * ★ 为什么不按行正则：这两类语句都可以跨行（本仓 `lift-aot-split-manifest` /
 *   `lift/no-gpu-refuses-start` / `lift-gpu-batch` 的依赖就是）—— 按行匹配会在"关键字与实参不在同一行"时判不了。
 * ★ 跳过引号 / `[=[…]=]` 里的括号；`#` 注释已由 `stripCmakeComments` 抹掉。
 * @param {string} text
 * @param {string} callName 形参名（`add_test` / `add_dependencies`）
 * @returns {string[]} 每项 = 一对**平衡括号**之间的文本（不含外层括号）；括号不配对的片段不报
 */
function cmakeCallBlocks(text, callName) {
  const blocks = [];
  const head = new RegExp(`\\b${callName}\\s*\\(`, 'g');
  let m;
  while ((m = head.exec(text)) !== null) {
    let i = m.index + m[0].length;
    const start = i;
    let depth = 1;
    while (i < text.length && depth > 0) {
      const ch = text[i];
      if (ch === '"') {
        i += 1;
        while (i < text.length) {
          if (text[i] === '\\') {
            i += 2;
            continue;
          }
          if (text[i] === '"') {
            i += 1;
            break;
          }
          i += 1;
        }
        continue;
      }
      if (ch === '[') {
        const br = /^\[(=*)\[/.exec(text.slice(i));
        if (br) {
          const close = `]${br[1]}]`;
          const end = text.indexOf(close, i + br[0].length);
          i = end < 0 ? text.length : end + close.length;
          continue;
        }
      }
      if (ch === '(') depth += 1;
      else if (ch === ')') depth -= 1;
      i += 1;
    }
    if (depth === 0) blocks.push(text.slice(start, i - 1));
    head.lastIndex = i;
  }
  return blocks;
}

/** 每个 `add_test(…)` 的括号内文本（`cmakeCallBlocks` 的专用入口） */
function addTestBlocks(text) {
  return cmakeCallBlocks(text, 'add_test');
}

/**
 * 切 CMake 实参：空白分隔；`"…"`（含 `\"` 转义）与 `[=[…]=]` / `[[…]]` 各算**一个** token。
 * @param {string} text 一段 `add_test(…)` 的括号内文本
 * @returns {string[]}
 */
function cmakeArgTokens(text) {
  const tokens = [];
  let i = 0;
  while (i < text.length) {
    const ch = text[i];
    if (/\s/.test(ch)) {
      i += 1;
      continue;
    }
    if (ch === '"') {
      let j = i + 1;
      let out = '';
      while (j < text.length) {
        if (text[j] === '\\') {
          out += text[j + 1] ?? '';
          j += 2;
          continue;
        }
        if (text[j] === '"') break;
        out += text[j];
        j += 1;
      }
      tokens.push(out);
      i = j + 1;
      continue;
    }
    if (ch === '[') {
      const br = /^\[(=*)\[/.exec(text.slice(i));
      if (br) {
        const close = `]${br[1]}]`;
        const end = text.indexOf(close, i + br[0].length);
        if (end >= 0) {
          tokens.push(text.slice(i + br[0].length, end));
          i = end + close.length;
          continue;
        }
      }
    }
    let j = i;
    while (j < text.length && !/\s/.test(text[j])) j += 1;
    tokens.push(text.slice(i, j));
    i = j;
  }
  return tokens;
}

/**
 * `add_test(NAME <x> COMMAND <y> …)` ⇒ CTest `<x>` 的**可执行 target** `<y>`。
 *
 * ★ 为什么这是唯一的权威来源：条目字段 `buildTarget`（见 `cmakeBuildArgs`）会变成
 *   `cmake --build <dir> --target <名>`。填错一个名字 ⇒ 那条变异**永远记「不可判定（构建失败）」**
 *   ⇒ 它再也不会证明"守卫会红"，而 `--list` 与汇总表**都看不出来**（与"`buildDir` 指向已删构建树、
 *   永远「不可判定」"是同一种失效）⇒ 判据必须**从 CMakeLists 派生**，⛔ 不手工维护第二张表。
 *
 * `COMMAND` 的三种形态（本仓现在只用前两种）：
 *   ① `COMMAND <裸名>` ⇒ target = `<裸名>`（最常见）；
 *   ② `COMMAND $<TARGET_FILE:<名>>` ⇒ target = `<名>`；
 *   ③ `COMMAND ${变量}` / 其它生成器表达式 / 路径 ⇒ **判不了**（返回 `ok:false`，⛔ 不猜）。
 *
 * @param {string} cmakeText
 * @param {string} ctestName
 * @returns {{found:false} | {found:true, ok:true, target:string} | {found:true, ok:false, why:string}}
 *   `found:false` = 文本里没有叫这个名字的 `add_test`；`ok:false` = 有，但 `COMMAND` 判不了。
 */
export function ctestCommandTarget(cmakeText, ctestName) {
  /** `COMMAND` 的第一个 token → 判据（三种形态，见函数头） */
  const classify = (cmd) => {
    if (typeof cmd !== 'string' || cmd === '') return { ok: false, why: 'COMMAND 是空的' };
    const target = /^\$<TARGET_FILE:([^>]+)>$/.exec(cmd);
    if (target) return { ok: true, target: target[1].trim() };
    if (cmd.startsWith('${') || cmd.startsWith('$<')) {
      return { ok: false, why: `COMMAND 是变量 / 生成器表达式（${cmd}），推不出 target 名` };
    }
    if (/[\\/]/.test(cmd) || /\.(exe|cmake)$/i.test(cmd)) {
      return { ok: false, why: `COMMAND 是路径而不是 target 名（${cmd}）` };
    }
    return { ok: true, target: cmd };
  };
  const found = [];
  for (const body of addTestBlocks(stripCmakeComments(cmakeText))) {
    const tokens = cmakeArgTokens(body);
    const ni = tokens.findIndex((t) => t.toUpperCase() === 'NAME');
    if (ni < 0 || ni + 1 >= tokens.length) continue;
    if (tokens[ni + 1] !== ctestName) continue;
    const ci = tokens.findIndex((t, k) => k > ni + 1 && t.toUpperCase() === 'COMMAND');
    if (ci < 0 || ci + 1 >= tokens.length) {
      found.push({ ok: false, why: '没有 COMMAND（或 COMMAND 后面没有实参）' });
      continue;
    }
    found.push(classify(tokens[ci + 1]));
  }
  if (found.length === 0) return { found: false };
  // 同名 add_test 出现多次：只有"推出的 target 一致"才算判得了（否则 CTest 名有歧义）
  const distinct = [...new Set(found.map((f) => (f.ok ? `target:${f.target}` : `why:${f.why}`)))];
  if (distinct.length > 1) {
    return { found: true, ok: false, why: `同名 add_test 出现 ${found.length} 次且 COMMAND 不一致` };
  }
  return { found: true, ...found[0] };
}

/**
 * 一条 `add_test(NAME <x> COMMAND …)` 的 COMMAND 里**spawn 了哪些 target**（`$<TARGET_FILE:<名>>`）。
 *
 * ★ 为什么必须从 COMMAND 里取（⛔ 不按"名字像产品 exe"猜）：CTest 的可执行 target 只是**父进程**；
 *   父进程若把产品 exe 当子进程起（`$<TARGET_FILE:…>` 实参），那句变异的施加点可能落在**产品 exe 的 TU** 里
 *   ⇒ `cmake --build --target <守卫>` 不重建产品 exe ⇒ 守卫跑的是变异前的二进制 ⇒ **假绿**。
 *   判据见 `checkSpawnDependencies`（缺 `add_dependencies` 就报）。
 *
 * @param {string} cmakeText
 * @param {string} ctestName
 * @returns {{found:false} | {found:true, targets:string[]}} 按出现顺序去重的 target 名
 *   （同名 `add_test` 的 `COMMAND` 判不了时前面已经报过 —— 这里只看**第一次**匹配的块）
 */
export function ctestSpawnedTargets(cmakeText, ctestName) {
  const text = stripCmakeComments(cmakeText);
  for (const body of cmakeCallBlocks(text, 'add_test')) {
    const tokens = cmakeArgTokens(body);
    const ni = tokens.findIndex((t) => t.toUpperCase() === 'NAME');
    if (ni < 0 || ni + 1 >= tokens.length) continue;
    if (tokens[ni + 1] !== ctestName) continue;
    const ci = tokens.findIndex((t, k) => k > ni + 1 && t.toUpperCase() === 'COMMAND');
    const cmdTokens = ci < 0 ? [] : tokens.slice(ci + 1);
    const targets = [];
    for (const tok of cmdTokens) {
      const re = /\$<TARGET_FILE:([^<>]+)>/g;
      let mm;
      while ((mm = re.exec(tok)) !== null) {
        const name = mm[1].trim();
        if (name !== '' && !targets.includes(name)) targets.push(name);
      }
    }
    return { found: true, targets };
  }
  return { found: false };
}

/**
 * 某 target 声明过哪些 `add_dependencies(<target> <依赖…>)` 依赖（多行 / 多目标都摊平）。
 *
 * ★ 为什么读 CMake 而不是读构建图：CMake 已经是真源，我们只读 `add_test` / `add_dependencies`
 *   两类语句（见需求单 `REQ-01M7K2J7VXKJMK1BJ3H7YCVJFJ` 的「未做」：不做通用依赖图求解）。
 *
 * @param {string} cmakeText
 * @param {string} target
 * @returns {{deps:string[], unjudgeable:boolean}} `unjudgeable` = 有 `add_dependencies` 的第一实参是
 *   变量 / 生成器表达式 ⇒ "这个 target 到底有没有声明依赖"判不了（⛔ 不猜）
 */
export function addDependencyTargets(cmakeText, target) {
  const text = stripCmakeComments(cmakeText);
  const deps = [];
  let unjudgeable = false;
  for (const body of cmakeCallBlocks(text, 'add_dependencies')) {
    const tokens = cmakeArgTokens(body);
    if (tokens.length === 0) continue;
    const head = tokens[0];
    if (head === '' || head.startsWith('$')) {
      unjudgeable = true;
      continue;
    }
    if (head !== target) continue;
    for (const d of tokens.slice(1)) {
      if (d === '' || d.startsWith('$')) continue;
      if (!deps.includes(d)) deps.push(d);
    }
  }
  return { deps, unjudgeable };
}

/**
 * 该条目的 CTest **spawn 了产品 exe** 时，`add_dependencies(<buildTarget> <产品 exe>)` 在不在。
 *
 * ★ 为什么这是假绿面（本仓两次实测）：`buildTarget` 只重建守卫 exe；若变异落在产品 exe 的 TU 里
 *   （`aot_main.cpp` 之类），产品 exe 停在**变异前** ⇒ 守卫跑旧二进制 ⇒ 变异看起来"没红"，
 *   而 `--list`（只查 target 名对不对）完全看不出来。已修的两例：`cli-aot-flags` / `aot-audio-wiring`。
 * ★ 只查**清单里带 `buildTarget` 的条目**（不带 = 全量构建，天然安全）⇒ ⛔ 不要求"所有 CTest"都加依赖。
 * ★ product == buildTarget（自 spawn）⇒ 判据不适用（同一个 exe，本来就会重建）。
 *
 * @returns {{applicable:boolean, problem?:string}} `applicable` = 真有跨 target 的 spawn（判过）
 */
function checkSpawnDependencies({ cmakeRel, text, ctestName, buildTarget, buildDir }) {
  const sp = ctestSpawnedTargets(text, ctestName);
  if (!sp.found) return { applicable: false }; // 前面已报"找不到 add_test"
  const foreign = sp.targets.filter((t) => t !== buildTarget);
  if (foreign.length === 0) return { applicable: false }; // 自 spawn / 不 spawn ⇒ 不需要依赖
  const ad = addDependencyTargets(text, buildTarget);
  const missing = foreign.filter((t) => !ad.deps.includes(t));
  if (missing.length === 0) return { applicable: true };
  return {
    applicable: true,
    problem:
      `buildTarget 静态检查：CTest \`${ctestName}\` 该用例 spawn 产品 exe ` +
      missing.map((t) => `\`${t}\`（\`$<TARGET_FILE:${t}>\`）`).join(' / ') +
      `，但缺 add_dependencies ⇒ 需要这一行：` +
      missing.map((t) => `\`add_dependencies(${buildTarget} ${t})\``).join(' / ') +
      `（${cmakeRel}）⇒ \`cmake --build --target ${buildTarget}\` 只会重建守卫 exe，产品 exe 停在变异前` +
      ` ⇒ 该变异会**假绿**（条目 buildDir=${buildDir}）` +
      (ad.unjudgeable ? '；另有 add_dependencies 的 target 是变量，判不了' : ''),
  };
}

/**
 * 条目字段 `buildTarget` 还成立吗（只读；判据 = `ctestCommandTarget`，来源 = 该 `buildDir` 所属工程的
 * `CMakeLists.txt` 的 `add_test(NAME … COMMAND …)`）。
 *
 * ★ 为什么它必须和 `from` 的存在性检查在**同一趟**里（⛔ 不新增第二次遍历）：`--list` 一次就把
 *   "清单与源文件 / CMakeLists 对不上"全部报出来，而不是等全量跑到那一条。
 * ★ 三类失配都**不可判定**、都不许静默放过：
 *   a. CTest 名在 CMakeLists 里找不到 / `COMMAND` 判不了 ⇒ 推不出 target（⛔ 不猜）；
 *   b. 推得出，但**不等于**条目的 `buildTarget` ⇒ 点名"应为 X，实为 Y"；
 *   c. target 名对，但该 CTest **spawn 了产品 exe** 而 CMakeLists 缺
 *      `add_dependencies(<buildTarget> <产品 exe>)` ⇒ 变异落在产品 exe 的 TU 里时**假绿**
 *      （判据 = `checkSpawnDependencies`；只查带 `buildTarget` 的条目，⛔ 不要求"所有 CTest"都加依赖）。
 * @param {object} m 清单条目
 * @param {string} root 仓库根
 * @param {Map<string,string|{error:string}>} cmakeTexts 同一趟里的 CMakeLists 文本缓存（按相对路径）
 * @returns {{checked:boolean, spawn?:'checked'|'not-applicable'|'problem', problem?:string}}
 *   `checked` = 真比对过（判据成立）；`spawn` = spawn 依赖判过的结果（不适用 = 自 spawn / 不 spawn）；
 *   `problem` = 失配原因
 */
function checkBuildTarget(m, root, cmakeTexts) {
  if (m?.buildTarget === undefined) return { checked: false }; // 不带 = 全量构建，判据不适用
  const buildDir = String(m.buildDir ?? CTEST_BUILD_DIR);
  const name =
    typeof m.ctest === 'string' && m.ctest !== ''
      ? m.ctest
      : String(m.guard ?? '').startsWith('ctest:')
        ? String(m.guard).slice('ctest:'.length)
        : null;
  if (typeof m.buildTarget !== 'string' || m.buildTarget === '') {
    return { checked: false, problem: `buildTarget 不是非空字符串（${JSON.stringify(m.buildTarget)}）` };
  }
  if (name === null) {
    return {
      checked: false,
      problem: `带 buildTarget 却不是 CTest 条目（guard=${JSON.stringify(m.guard)}）⇒ 判不了它对应哪条 add_test`,
    };
  }
  const cmakeRel = path.join(path.dirname(buildDir), 'CMakeLists.txt');
  let text = cmakeTexts.get(cmakeRel);
  if (text === undefined) {
    try {
      text = fs.readFileSync(path.join(root, cmakeRel), 'utf8');
    } catch (err) {
      text = { error: err.code === 'ENOENT' ? '文件不存在' : err.message };
    }
    cmakeTexts.set(cmakeRel, text);
  }
  if (typeof text !== 'string') {
    return {
      checked: false,
      problem: `buildTarget 静态检查：读不了 ${cmakeRel}（${text.error}）⇒ 判不了它注册的可执行 target（条目 buildDir=${buildDir}）`,
    };
  }
  const d = ctestCommandTarget(text, name);
  if (!d.found) {
    return {
      checked: false,
      problem:
        `buildTarget 静态检查：${cmakeRel} 里找不到 add_test(NAME ${name} …) ⇒ 判不了它的可执行 target` +
        `（条目 buildDir=${buildDir}）`,
    };
  }
  if (!d.ok) {
    return {
      checked: false,
      problem: `buildTarget 静态检查：add_test ${name} 的 COMMAND 判不了（${d.why}）（条目 buildDir=${buildDir}）`,
    };
  }
  if (d.target !== m.buildTarget) {
    return {
      checked: true,
      problem:
        `buildTarget 静态检查：应为 ${d.target}，实为 ${m.buildTarget}` +
        `（条目 buildDir=${buildDir}；来源 ${cmakeRel} 的 add_test(NAME ${name} … COMMAND …)）`,
    };
  }
  // ★ target 名对了还不够：若这条 CTest 的 COMMAND **spawn 了别的产品 exe**（`$<TARGET_FILE:X>`，
  //   X ≠ buildTarget），`--target buildTarget` 不会重建 X ⇒ 变异落在 X 的 TU 里时**假绿**。
  //   判据 = 同一个 CMakeLists 里必须有 `add_dependencies(buildTarget X)`（`checkSpawnDependencies`）。
  const spawn = checkSpawnDependencies({
    cmakeRel,
    text,
    ctestName: name,
    buildTarget: m.buildTarget,
    buildDir,
  });
  if (spawn.problem) return { checked: true, spawn: 'problem', problem: spawn.problem };
  return { checked: true, spawn: spawn.applicable ? 'checked' : 'not-applicable' };
}

/**
 * 一条变异的**施加点**在当前源文件里还成立吗（只读：不构建、不施加变异）。
 *
 * ★ 为什么要这一步（实测，2026-11-10，`REQ-01M70KGDXSKDVK7MCJYFABXERH` 的根因）：
 *   原先只有"全量跑到那一条"才报 `⚠ 变异点没找到` —— 那是**清单过期**（源文件变了、`from`
 *   已不是子串），⛔ 不是"守卫没红"。代价：要等整轮跑完才看得见，而且只在那一条上闪一下。
 *   上一轮里 `from` 就这样**静默积累了 5 条**（局部变量改名 `def`→`local` / 代码搬进 lambda
 *   ⇒ 缩进变 / 日志文案改写 / 清理点搬家 / 判据口径加严）—— 每一条都让"守卫自检"变成空转。
 *   ⇒ 存在性检查必须**静态、O(清单)**：`--list` 一次就读完全部源文件，一条也不用真的施加。
 *
 * 判据（每条 `{file, from}`）：
 *   ① `file` 存在（相对仓库根）且**不是目录**；② `from` 是非空字符串；③ `from` 是文件内容的**子串**。
 *   ★ `file` 声明成**目录 / 多文件 / glob** 时 `from` 该落在哪一份里清单说不出来 ⇒ **跳过并报出来**
 *     （⛔ 不静默放过：那会重新变回"看起来检查过了"）。
 *   ④ ★ 可选字段 `buildTarget`：必须**等于**由 `add_test(NAME <ctest> COMMAND <target> …)` 推出的
 *     可执行 target（`checkBuildTarget` / `ctestCommandTarget`）。判不了的（找不到 add_test / COMMAND 是
 *     变量）也算失配 —— 填错的 target 只会让那条变异**永远「不可判定（构建失败）」**。
 *     ⑤ ★ 该 CTest 的 COMMAND 若 **spawn 了别的产品 exe**（`$<TARGET_FILE:X>`，X ≠ buildTarget），
 *     同一 CMakeLists 必须有 `add_dependencies(buildTarget X)`（`checkSpawnDependencies`）；缺了同样算失配 ——
 *     否则 `--target buildTarget` 只重建守卫 exe，变异落在产品 exe 的 TU 里时**假绿**。
 *     ⛔ 只查带 `buildTarget` 的条目（不带 = 全量构建，天然安全）。
 *
 * @param {Array<{file:string, from:string, what:string}>} mutations 清单（真清单或其副本）
 * @param {string} [root] 仓库根（测试用临时根目录）
 * @returns {{checked:number, problems:Array<{file:string, what:string, why:string}>,
 *            skipped:Array<{file:string, what:string, why:string}>, targetChecked:number,
 *            spawnChecked:number, spawnNotApplicable:number}}
 *   `checked` = **真验过 `from`**（file 可读 + `from` 是子串）的条数；`problems` = 失配
 *   （`from` / `buildTarget` / spawn 依赖三类）；`skipped` = `from` 静态检查不适用的条目（附原因）；
 *   `targetChecked` = **真比对过 `buildTarget`** 的条数；`spawnChecked` = 其中**真有跨 target spawn
 *   且 `add_dependencies` 在场**的条数；`spawnNotApplicable` = 带 buildTarget 但**不 spawn 别的 target**
 *   （自 spawn / 无生成器表达式）⇒ 判据不适用。
 */
export function staticManifestCheck(mutations, root = ROOT) {
  const problems = [];
  const skipped = [];
  const cmakeTexts = new Map(); // CMakeLists 文本缓存（同一趟里只读一次 / 一个文件）
  let checked = 0;
  let targetChecked = 0;
  let spawnChecked = 0;
  let spawnNotApplicable = 0;
  for (const m of mutations) {
    const file = String(m?.file ?? '');
    const what = String(m?.what ?? '');
    // ④ ★ `buildTarget` 的静态存在性检查（与 `from` 的检查**同一趟**；只读 CMakeLists）
    const t = checkBuildTarget(m, root, cmakeTexts);
    if (t.checked) targetChecked += 1;
    if (t.spawn === 'checked') spawnChecked += 1;
    else if (t.spawn === 'not-applicable') spawnNotApplicable += 1;
    if (t.problem) problems.push({ file, what, why: t.problem });
    // ① 多文件 / glob 声明：静态检查不适用（必须报出来，⛔ 不静默）
    if (file === '' || /[*?[\]{}]/.test(file)) {
      skipped.push({ file, what, why: 'file 是多文件 / glob 声明 ⇒ 静态检查不适用' });
      continue;
    }
    const abs = path.join(root, file);
    let text;
    try {
      if (fs.statSync(abs).isDirectory()) {
        skipped.push({ file, what, why: 'file 是目录（多文件声明）⇒ 静态检查不适用' });
        continue;
      }
      text = fs.readFileSync(abs, 'utf8');
    } catch (err) {
      problems.push({ file, what, why: err.code === 'ENOENT' ? 'file 不存在' : `file 读不了（${err.message}）` });
      continue;
    }
    if (typeof m?.from !== 'string' || m.from === '') {
      problems.push({ file, what, why: 'from 不是非空字符串' });
      continue;
    }
    checked += 1;
    // ② `from` 必须是**当前**文件内容的子串（`String.prototype.includes` = 逐字节，不做规范化）
    if (!text.includes(m.from)) problems.push({ file, what, why: 'from 片段已不存在' });
    // ③ ★ 必须**恰好出现一次**：`:2781` 的 `before.replace(m.from, m.to)` 是字符串模式（**无 `/g`**）
    //    ⇒ 命中多处时**静默只替换第一处**，对错完全取决于行序（换成"改到别处"就假绿、改到自己就假红，
    //    两种都**不可观测**）⇒ 必须在施加之前挡下，⛔ 不是 warning。
    //    ⛔ 不开 `allowMultiple` 豁免口子：那会让这条判据退化成"清单说了算"。
    const occurrences = text.split(m.from).length - 1;
    if (occurrences > 1) {
      problems.push({
        file,
        what,
        why: `from 片段出现 ${occurrences} 次（必须恰好 1 次；否则 replace 只改第一处，对错取决于行序）`,
      });
    }
  }
  return { checked, problems, skipped, targetChecked, spawnChecked, spawnNotApplicable };
}

/* ───────────────────── 崩溃安全：预写日志（journal）与启动自愈 ───────────────────── */

/**
 * journal 的位置（相对仓库根；`/.tmp` 已在 `.gitignore` 里）。
 * ★ `AMAYUI_MUTATE_JOURNAL=<绝对路径>` 只给守卫测试注入用：让测试把 journal 指到
 *   `.tmp/` 下的临时目录，而**不碰真实工作树**。生产环境不要设置 —— 否则自愈盯的是另一个文件。
 */
export const JOURNAL_REL = '.tmp/mutate-check/journal.json';

/** journal 的绝对路径：`root` 下的缺省位置，或被 `AMAYUI_MUTATE_JOURNAL` 覆盖 */
export function resolveJournalPath(root = ROOT) {
  const override = process.env.AMAYUI_MUTATE_JOURNAL;
  return override ? path.resolve(override) : path.join(root, JOURNAL_REL);
}

/** 原子写：同目录临时文件 + `rename`（rename 在同一文件系统上是原子的） */
function atomicWriteFile(file, text) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  const tmp = `${file}.${process.pid}.tmp`;
  fs.writeFileSync(tmp, text, 'utf8');
  fs.renameSync(tmp, file);
}

/**
 * 读 + 校验 journal。
 * @returns {{ok:true, exists:boolean, entries:object[]} | {ok:false, exists:boolean, why:string, entries:object[]}}
 *   ★ `exists:false` = 没有 journal（正常：上次跑完 / 从没跑过）—— 不是错误。
 *   ★ `ok:false` = **拒绝运行**的一类：非法 JSON / 形态不对 / 条目指向仓库外。
 */
export function readMutationJournal(journalPath, root = ROOT) {
  let text;
  try {
    text = fs.readFileSync(journalPath, 'utf8');
  } catch (err) {
    if (err.code === 'ENOENT') return { ok: true, exists: false, entries: [] };
    return { ok: false, exists: true, why: `读不了 journal（${err.message}）`, entries: [] };
  }
  let doc;
  try {
    doc = JSON.parse(text);
  } catch (err) {
    return { ok: false, exists: true, why: `journal 不是合法 JSON（${err.message}）`, entries: [] };
  }
  if (doc === null || typeof doc !== 'object' || Array.isArray(doc)) {
    return { ok: false, exists: true, why: 'journal 顶层不是对象', entries: [] };
  }
  if (doc.version !== 1) {
    return { ok: false, exists: true, why: `journal 版本不认识：${JSON.stringify(doc.version)}（本工具只认 1）`, entries: [] };
  }
  if (!Array.isArray(doc.entries)) {
    return { ok: false, exists: true, why: 'journal 的 `entries` 不是数组', entries: [] };
  }
  const entries = [];
  for (let i = 0; i < doc.entries.length; i += 1) {
    const e = doc.entries[i];
    const at = `entries[${i}]`;
    if (e === null || typeof e !== 'object' || Array.isArray(e)) return { ok: false, exists: true, why: `${at} 不是对象`, entries: [] };
    if (typeof e.file !== 'string' || e.file === '') return { ok: false, exists: true, why: `${at}.file 不是非空字符串`, entries: [] };
    if (typeof e.before !== 'string') return { ok: false, exists: true, why: `${at}.before 不是字符串`, entries: [] };
    if (typeof e.mutated !== 'string') return { ok: false, exists: true, why: `${at}.mutated 不是字符串`, entries: [] };
    if (e.guard !== undefined && typeof e.guard !== 'string') return { ok: false, exists: true, why: `${at}.guard 不是字符串`, entries: [] };
    if (e.ctest !== undefined && typeof e.ctest !== 'string') return { ok: false, exists: true, why: `${at}.ctest 不是字符串`, entries: [] };
    if (e.buildDir !== undefined && typeof e.buildDir !== 'string') return { ok: false, exists: true, why: `${at}.buildDir 不是字符串`, entries: [] };
    const rel = path.relative(root, path.resolve(root, e.file));
    if (rel === '' || rel.startsWith('..') || path.isAbsolute(rel)) {
      return { ok: false, exists: true, why: `${at}.file 不在仓库根内（${e.file}）`, entries: [] };
    }
    entries.push(e);
  }
  return { ok: true, exists: true, entries };
}

/**
 * 原子写 journal（条目为空 ⇒ 删除文件，恢复"跑完/没跑过"的正常状态）。
 * ★ 调用点必须保证：**写盘成功之后**才去动被变异的文件（预写日志的意义就在这里）。
 */
export function writeMutationJournal(journalPath, entries) {
  if (!entries.length) {
    fs.rmSync(journalPath, { force: true });
    return;
  }
  atomicWriteFile(
    journalPath,
    `${JSON.stringify(
      { version: 1, tool: 'tools/mutate-check.mjs', pid: process.pid, updatedAt: new Date().toISOString(), entries },
      null,
      2,
    )}\n`,
  );
}

/**
 * 判定一个条目与磁盘现状的关系（**只读，不写**）。
 * @returns {{state:'before'} | {state:'mutated'} | {state:'conflict', why:string}}
 *   - `before`  ⇒ 无需恢复（也许上次已还原、没来得及删 journal）；
 *   - `mutated` ⇒ 这就是上次没复原的变异态，要写回 `before`；
 *   - `conflict`⇒ **第三种内容**（人改过 / 文件没了）⇒ 不能安全恢复。
 */
export function classifyJournalEntry(root, entry) {
  const abs = path.join(root, entry.file);
  let cur;
  try {
    cur = fs.readFileSync(abs, 'utf8');
  } catch (err) {
    return { state: 'conflict', why: err.code === 'ENOENT' ? '文件不存在' : `读不了（${err.message}）` };
  }
  if (cur === entry.before) return { state: 'before' };
  if (cur === entry.mutated) return { state: 'mutated' };
  return { state: 'conflict', why: '内容既不是 before 也不是 mutated（可能被别人改过）' };
}

/**
 * **启动自愈**：发现上次未复原的变异就恢复；判不了就拒绝运行（一个字节也不写）。
 *
 * 判据（按顺序）：
 * 1. 没有 journal ⇒ 幂等无操作（`{ok:true, existed:false}`）；
 * 2. journal 读不了 / 非法 / 形态不对 ⇒ **拒绝运行**（`reason:'invalid'`，journal 保留）；
 * 3. 先对**全部**条目做判定：任一条是第三种内容 ⇒ **拒绝运行**（`reason:'conflict'`，
 *    **不写任何文件**、journal 保留）—— 部分恢复比不恢复更危险；
 * 4. 全部可判 ⇒ 逐条写回 `before`；有 CTest 守卫信息的条目再**重建构建目录**
 *    （源文件还原 ≠ exe 还原）。重建失败 ⇒ journal 保留、`reason:'rebuild-failed'`；
 * 5. 全部成功 ⇒ 删除 journal，打印 `已从上次中断恢复 N 个文件`。
 *
 * @param {object} opts
 * @param {string} [opts.root]         仓库根（测试用临时目录）
 * @param {string} [opts.journalPath]  journal 路径（缺省 `resolveJournalPath(root)`）
 * @param {(line:string)=>void} [opts.log] 报告出口（缺省 stderr）
 * @param {typeof buildCtestTargets} [opts.build] 构建入口（测试注入假实现，避免真跑 cmake）
 */
export function recoverMutationJournal({
  root = ROOT,
  journalPath = resolveJournalPath(root),
  log = (line) => console.error(line),
  build = buildCtestTargets,
} = {}) {
  const loaded = readMutationJournal(journalPath, root);
  if (!loaded.ok) {
    log(`✗ 拒绝运行：${loaded.why}（journal：${journalPath}，已保留）。`);
    return { ok: false, reason: 'invalid', restored: 0, journalKept: true, why: loaded.why };
  }
  if (!loaded.exists) return { ok: true, existed: false, restored: 0, rebuilt: 0 };

  // ① 全部判定完再动手：任一条判不了 ⇒ 一个字节也不写
  const plan = [];
  const conflicts = [];
  for (const entry of loaded.entries) {
    const c = classifyJournalEntry(root, entry);
    if (c.state === 'conflict') conflicts.push({ file: entry.file, why: c.why });
    else plan.push({ entry, state: c.state });
  }
  if (conflicts.length) {
    log(
      `✗ 工作树内容与 journal 不符，不能安全恢复（journal 保留：${journalPath}）：\n` +
        conflicts.map((c) => `  - ${c.file}：${c.why}`).join('\n'),
    );
    return { ok: false, reason: 'conflict', restored: 0, journalKept: true, conflicts };
  }

  // ② 只写回"盘上确实是变异文"的那些（`before` 的属于"已还原、没来得及删 journal"）
  let restored = 0;
  for (const { entry, state } of plan) {
    if (state !== 'mutated') continue;
    fs.writeFileSync(path.join(root, entry.file), entry.before, 'utf8');
    restored += 1;
  }

  // ③ CTest 守卫：源文件还原了，exe 里可能还是变异版 ⇒ 按条目重建（去重）
  //   ★ **全量**（⛔ 不按 `buildTarget`）：journal 里没有 buildTarget 的信息，而且"自愈"的语义是
  //     "把整棵树撤干净" —— 只重建守卫那个 target 会把别的 exe 留在变异版（静默错）。
  const buildDirs = [...new Set(loaded.entries.filter((e) => e.ctest).map((e) => e.buildDir ?? CTEST_BUILD_DIR))];
  for (const dir of buildDirs) {
    const r = build(null, dir);
    if (r?.error || r?.status !== 0) {
      log(
        `✗ 恢复后重建失败（${dir}，${r?.error ? r.error.message : `退出码 ${r?.status}`}）` +
          '：exe 可能仍是变异版 ⇒ journal 保留，下次启动会再试。',
      );
      return { ok: false, reason: 'rebuild-failed', restored, rebuilt: 0, journalKept: true, buildDir: dir };
    }
  }

  fs.rmSync(journalPath, { force: true });
  log(`已从上次中断恢复 ${restored} 个文件${buildDirs.length ? `，并重建了 ${buildDirs.length} 个构建目录` : ''}。`);
  return { ok: true, existed: true, restored, rebuilt: buildDirs.length };
}

/* ─────────────────── 运行期：journal 维护 + 信号恢复（SIGINT / SIGTERM） ─────────────────── */

/** 当前已施加、尚未（确认）还原的条目 —— 信号恢复读它 */
let appliedEntries = [];
/** 当前这次运行的 journal 路径（信号恢复用它清理） */
let activeJournalPath = null;
/** 只安装一次，避免重复 main() 时堆监听器 */
let signalGuardsInstalled = false;
/** 防止两个信号重入恢复 */
let restoringFromSignal = false;

/** 把 `entry` 记进 journal（★ 必须在动文件**之前**调用） */
function journalAdd(journalPath, entries, entry) {
  entries.push(entry);
  writeMutationJournal(journalPath, entries);
  appliedEntries.push(entry);
}

/** 还原并比对通过之后，把条目从 journal 移除（清空时删除文件） */
function journalDrop(journalPath, entries, entry) {
  const i = entries.indexOf(entry);
  if (i >= 0) entries.splice(i, 1);
  appliedEntries = appliedEntries.filter((e) => e !== entry);
  writeMutationJournal(journalPath, entries);
}

/**
 * 信号恢复：把当前已施加的变异**同步**写回原文（只在盘上仍是变异文时写，⛔ 不覆盖别人的改动），
 * CTest 条目重建构建目录，然后删 journal 并退出。
 * ★ `SIGKILL` / 断电走不到这里 —— 那一档由下次启动的 `recoverMutationJournal` 兜底。
 */
function restoreOnSignal(signal) {
  if (restoringFromSignal) return;
  restoringFromSignal = true;
  const code = signal === 'SIGINT' ? 130 : 143;
  const n = appliedEntries.length;
  // ★ **先收在飞的 wrapper 树，再写回 / 重建**（复审裁决的顺序）：改 async 之后信号真的会在 `await`
  //   期间派发（旧的 `Atomics.wait` 把它挡住 ⇒ 这条路径从没被走到过）。留到重建之后才杀，Windows 上
  //   就是"边重建边跑 ctest"⇒ 构建目录里的 exe 还被占着（那正是 `buildCtestTargets` 重试要兜的抖动）。
  if (activeTimedPid) {
    killProcessTree(activeTimedPid);
    activeTimedPid = null;
  }
  try {
    for (const entry of appliedEntries) {
      const abs = path.join(ROOT, entry.file);
      let cur = null;
      try {
        cur = fs.readFileSync(abs, 'utf8');
      } catch {
        /* 文件没了 ⇒ 不写（交给了 journal 的下次自愈） */
      }
      if (cur === entry.mutated) fs.writeFileSync(abs, entry.before, 'utf8');
    }
    const dirs = [...new Set(appliedEntries.filter((e) => e.ctest).map((e) => e.buildDir ?? CTEST_BUILD_DIR))];
    // ★ **全量**（⛔ 不按 `buildTarget`）：这里不知道"当前这条有没有 buildTarget"，而且信号路径的
    //   语义是"把我的改动彻底撤干净" ⇒ 必须让每个 exe 都回到基线。
    for (const dir of dirs) buildCtestTargets(null, dir);
    if (activeJournalPath) fs.rmSync(activeJournalPath, { force: true });
    appliedEntries = [];
    console.error(`\n✗ 收到 ${signal}：已把 ${n} 个已施加的变异写回原文并退出（journal 已清理）。`);
  } catch (err) {
    console.error(
      `\n✗ 收到 ${signal}：同步恢复失败（${err.message}）—— journal 保留在 ${activeJournalPath}，下次启动会自愈。`,
    );
  }
  process.exit(code);
}

function installSignalGuards(journalPath) {
  activeJournalPath = journalPath;
  if (signalGuardsInstalled) return;
  signalGuardsInstalled = true;
  process.on('SIGINT', () => restoreOnSignal('SIGINT'));
  process.on('SIGTERM', () => restoreOnSignal('SIGTERM'));
}

export const DOMAIN = {
  id: 'mutate',
  title: '守卫自检（变异测试）：改坏一处关键常量 ⇒ 确认指定守卫**当场红**',
  data: [
    '**工作树里被守卫覆盖的源文件**（`packages/age-format/src/asm/*.mts` · `apps/emulator/src/model/*.ts` · `apps/emulator-new/src/**` · `apps/emulator-cxx/src/core/*.cpp` · `apps/emulator-lift/src/**`）—— ★ **临时改写后必还原**',
    '`tools/mutate-check.mjs` 里的**变异清单**（本工具的真源：一处破坏 + 该抓它的守卫）',
    '**CTest 类条目**（`guard: \'ctest:<名字>\'`）会重建 + 跑那一条 CTest（还原后也重建成基线）；★ 看条目的 `buildDir` 决定构建哪个工程（缺省 `apps/emulator-cxx/out`，emulator-lift 条目显式写 `apps/emulator-lift/out`）；★ 单测超时缺省按守卫名分层（普通 120 s；名字含独立段 `assets` / `external` 600 s；`--ctest-timeout <秒>` 覆盖）⇒ 超时 = **不可判定（超时）**、收进程树、继续下一条，⛔ 不是"守卫红了"；★ 条目带 `optInEnv`（如 `LIFT_STRESS`）= 该 CTest 是**配置期 opt-in**（注册在 `if(... AND DEFINED ENV{…})` 里）⇒ 没设该 env 时记「不可判定（本机未启用）」、⛔ 不混进「⛔ 守卫不存在」（注册被删）',
    '**预写日志** `.tmp/mutate-check/journal.json`（gitignored；动文件前原子落盘，逐条还原后移除，全清时删除）—— 中途被 SIGKILL / 断电打断后，下次启动靠它自愈或拒绝运行',
  ],
  access: 'r（读原文进内存）→ **w journal（预写日志，原子：临时文件 + rename）**→ rw（写入变异）→ **w（还原，且比对全文）**；CTest 类条目额外重建该条目的 `buildDir`（缺省 `apps/emulator-cxx/out`；生成物，已 gitignore）；★ 启动时先自愈 journal（判不了就拒绝运行，退出码 3，journal 保留）；★ 不碰旧仓',
  tool: 'tools/mutate-check.mjs',
};

export const OPERATIONS = [
  { name: 'check', argv: [], mutates: true, summary: '★ 逐条施加变异 ⇒ 跑指定守卫（`node --test` 用例，或 `ctest:<名字>` 的 CTest）⇒ 要求退出码非 0，最后**逐条还原并比对全文**（会同步恢复 SIGINT/SIGTERM；SIGKILL 后下次启动靠 journal 自愈）；★ CTest 带**单测超时**：超时 = 不可判定（超时）、收掉进程树、继续下一条（退出码 5），⛔ 不记成"守卫红了"' },
  { name: 'list', argv: ['--list'], mutates: false, summary: '只列变异清单（不动任何变异文件；但**启动时仍会先自愈 journal** —— 上次留下的变异态不该因为"只看清单"而继续存在）；★ 顺带做**静态存在性检查**：`file` 存在 + `from` 是该文件内容的子串 + `buildTarget` 等于 `add_test(NAME … COMMAND …)` 推出的可执行 target + 该 CTest spawn 的产品 exe（`$<TARGET_FILE:X>`，X ≠ buildTarget）有 `add_dependencies(buildTarget X)`（不构建、不施加变异），失配 ⇒ 非 0 退出' },
];

export { MUTATIONS };

/**
 * 变异清单：每条 = 一处"已知的破坏" + 应该抓住它的守卫。
 * ★ 口径（`AGENTS.md` §10 / `docs/03-emulator/README.md` §0.1）：**每个守卫留一条代表**。
 *   条目的职责是证明"这个守卫**会**红"（不然它会烂成恒真断言），⛔ **不是**给每个缺陷 / 每个常量
 *   各配一条 —— 那样清单会随修 bug 的轮次线性膨胀，而每条都要花一次构建 + 一次实跑来"自证"。
 *   新增守卫时补一条代表；修好一个缺陷时**不要**顺手再补一条（那条缺陷的历史进 `defects.md`）。
 * ★ CTest 条目**顺手填 `buildTarget`**（= 该用例 `add_test(NAME <x> COMMAND <y> …)` 的可执行 target，
 *   ⛔ 常常 ≠ CTest 名，例：`aot-window-profile` ⇒ `lift-aot-window-profile`）：值错了
 *   `cmake --build --target` 会失败 ⇒ 那条变异**永远记「不可判定（构建失败）」** ⇒ 它再也不会
 *   证明"守卫会红"。⇒ `--list` 的静态检查逐条比对这张映射（`ctestCommandTarget` / `checkBuildTarget`）。
 */

// ═════════════════════════════════════════════════════════════════════════════════════════════
// ★★★ 准备添加条目之前，先重新评估「是否真的需要加」 ★★★
//
// 本清单**不是**"新守卫 / 新开关 / 新功能 ⇒ 配一条"的打卡表。**默认答案是「不加」。**
// 依据 `AGENTS.md` §16：本仓接受回归与隐藏 bug，不靠"提前发现"写测试；守卫只为
// "变了就是静默 bug"而写（§10 三问），**同一类失效只留一条代表**（已覆盖 ⇒ 不加）。
//
// 加之前逐条回答：
//   ① 这条变异证明的是哪一类**静默**失效（用户可见的值错 / 数据损坏，而不是"看着不对"）？
//   ② 现有条目 / 现有守卫能不能覆盖同一类？能 ⇒ 不加。
//   ③ 它是不是只为"本轮新加的 CTest / 新开关"服务？是 ⇒ **先问用户**，不要顺手加。
//   ④ 代价：单条约 110 s（2 次增量构建 + 3 次 ctest + 收尾全量重建）；全量十几分钟起，
//      且会**临时改写工作树里的源文件**、抢 CPU 污染墙钟读数（§5.3）。
//
// ⇒ ①「静默错」+ ②「无覆盖」+ ③「用户点头」三条同时成立才加；否则把理由写进提交说明 /
//    报告，**不要**动这张表。⛔ 不要因为"新写了守卫"就补一条。
// ═════════════════════════════════════════════════════════════════════════════════════════════
const MUTATIONS = [
  // ── 本机私有清单覆盖（平台相关路径）──
  {
    file: 'tools/lib/manifest.mjs',
    from: '  if (local) manifest.roots = { ...(manifest.roots ?? {}), ...local.roots };',
    to: '  if (local) void local;',
    guard: 'tools/test/manifest-local.test.mjs',
    what: '本机私有覆盖被静默忽略 ⇒ 换一台机器（win32 ↔ macOS）所有来源根都指向另一台机器的路径',
  },

  // ── 清单写入口的闸门：「不新增失败」（★ 改回"零失败"或让差集恒空 ⇒ 缺件机器上写不进去 / 什么都能写进去）──
  {
    file: 'tools/lib/manifest.mjs',
    from: '  return failureKeys(afterReport).filter((k) => !before.has(k));',
    to: '  return [];',
    guard: 'tools/test/corpus-manifest.test.mjs',
    what: '写入口的差集恒空 ⇒ **新写入自己引出来的失败也不再挡**（清单变成"写什么是什么"；`REQ-01M52F9K25YNPJEXQ74QE4CT9Z` 的判据 1 另一半）',
  },

  // ── 台账锚点的 PE 映射（★ 偏移整体少 0x1000 ⇒ 观察静默落到**前一个函数的体内**，而"读到字节"看起来正常）──
  {
    file: 'tools/lib/ledger.mjs',
    from: '      return { rva, imageBase, section: name, offset: rawPtr + (rva - va) };',
    to: '      return { rva, imageBase, section: name, offset: rawPtr + (rva - va) - 0x1000 };',
    guard: 'tools/test/ledger.test.mjs',
    what: 'EA → 文件偏移整体少一页 0x1000（= 那次误判里"工具打 0x95a20"那个数）⇒ 段内函数起点的字节不再是 `.lst` 里那条指令的编码',
  },

  // ── 台账摘要棘轮（★ 模拟"只给 len 就算齐"⇒ 缺摘要的观察可以静默进台账，而 sha256 是唯一证据）──
  {
    file: 'tools/lib/ledger.mjs',
    from: '      if (a.len === undefined || a.sha256 === undefined) {',
    to: '      if (a.len === undefined) {',
    guard: 'tools/test/ledger-reference-bin-digest.test.mjs',
    what: '缺摘要的判据从"`len` 或 `sha256` 缺一即算缺"缩成"只缺 `len` 才算缺" ⇒ 只给 `len` 的 `reference` `bin` 锚被当成齐的（写路径与门禁同时失守：换了二进制也验不出来）',
  },


  // ── wait-subagent 插件：`any_of` 必须如实交回“谁还在跑” ──
  //   ★ 把 `pending` 抹成 `[]` ⇒ 模型以为“都结束了”，于是不再等剩下的 completion notice。
  {
    file: 'plugins/wait-subagent/index.mjs',
    from: 'pending: targets.map((target) => tokenOf(target.childId)),',
    to: 'pending: [],',
    guard: 'plugins/wait-subagent/test/plugin.test.mjs',
    what: 'any_of 的 already_finished 不再列出仍在跑的 child ⇒ “还有人没结束”被当成“都结束了”',
  },

  // ── wait-subagent 插件：同一同步边上“人消息优先于 end” ──
  //   ★ 拿掉这条 ⇒ 人正在等的那条插话被 end 吞掉（等待返回“finished”，而人消息没人看）。
  {
    file: 'plugins/wait-subagent/lib/wait.mjs',
    from:
      '      const pending = pendingHumanMessages(agent);\n' +
      '      if (pending.length > 0) {\n' +
      '        interjected(pending[0]);\n' +
      '        return;\n' +
      '      }',
    to:
      '      const pending = pendingHumanMessages(agent);\n' +
      '      if (false && pending.length > 0) {\n' +
      '        interjected(pending[0]);\n' +
      '        return;\n' +
      '      }',
    guard: 'plugins/wait-subagent/test/wait.test.mjs',
    what: 'end 与人消息同一同步边到达时不再优先报人插话 ⇒ 人正在等的那条消息被吞掉',
  },

  // ── fixtures：**一个文件只能有一个身份**（槽载荷 vs 系统容器）──
  //   ★ 去掉它 ⇒ 同一份 `SAVE76.DAT` 能同时登记成槽载荷与 `containers[]`，
  //     两条不变量会互相打架，而 `--list` / 守卫都看不出来。
  {
    file: 'tools/lib/samples.mjs',
    from: '    if (payloadNames.has(n)) bad.push(`containers 的 ${n} 与槽载荷重名（一个文件只能有一个身份）`);',
    to: "    if (false) bad.push('x');",
    guard: 'tools/test/fixtures-cli-write.test.mjs',
    what: '去掉"一个文件只能有一个身份" ⇒ 同一份文件能同时登记成槽载荷与系统容器',
  },

  // ── spec 证据分级：CTest 的档位看**注册位置**（顶层 = pure，块里 = assets）──
  //   ★ 把它退化成"一律 pure" ⇒ 装机流程里的 CTest（`if(EMULATOR_CXX_INSTALL_DIR)` 里注册的那些）
  //     会被当成"默认门禁就会跑"，于是**默认门禁根本不跑的用例**撑起了 reviewed。
  {
    file: 'tools/lib/ledger.mjs',
    from: "    if (hit) return depth > 0 ? 'assets' : 'pure';",
    to: "    if (hit) return 'pure';",
    guard: 'tools/test/spec.test.mjs',
    what: 'CTest 的档位退化成"一律 pure" ⇒ 装机流程里的用例被当成默认门禁会跑，撑起了 reviewed',
  },



  // ── 需求台账：写路径"报的落盘"必须与磁盘一致 ──
  //   ★ 写后守卫拒回时**仍按"已落盘"打印计划** ⇒ stdout 报成功、盘上什么都没有：
  //     这是"写路径静默说谎"，读 stdout 的人会把单子丢掉（同一张单实测被丢过两次）。
  {
    file: 'tools/requirements.mjs',
    from: '  if (res?.rollback) {',
    to: '  if (false) {',
    guard: 'tools/test/requirements-add-lands.test.mjs',
    what: '被写后守卫拒回时不再拒绝（继续按"已落盘"打印计划）⇒ stdout 报成功而盘上什么都没有',
  },

  // ── 发布链：AGF 缺省来源必须还是"入库件"（★ 别退回"每次重烧"）──
  //   ★ 退回 `dist/ui-bake` ⇒ 进包的字节变成"这次烧出来的"（字节等价不再成立），且默认路径绑在 headless Chrome 上。
  {
    file: 'tools/lib/release.mjs',
    from: '    agfDir: opts.baked ?? opts.agfDir ?? DEFAULT_AGF_DIR,',
    to: '    agfDir: opts.baked ?? opts.agfDir ?? DEFAULT_BAKED_DIR,',
    guard: 'tools/test/release-agf-source.test.mjs',
    what: '发布链的 AGF 缺省来源退回 `dist/ui-bake`（每次重烧）⇒ 又要 headless Chrome，且发出去的字节变成"这次烧出来的"',
  },

  // ── 覆盖清单的**逐字节**闸门（`REQ-01M7A5TZ91V3MRNEFDHWKN20MY`）──
  //   ★ 唯一写入口 = `lift sync --write`；手改一个字符（这里去掉 `_doc` 前的一个缩进空格）必须
  //     被 `lift check` / `tools/test/lift.test.mjs` 的逐字节断言抓住。选缩进而不是字面内容的理由：
  //     **字段级**断言（reason 逐字 / kind / schema）全都看不见它 —— 只有字节比较能红。
  //   ★ 守卫用纯档（不读 PE）：它用「C++ 注册表 + 派生缺口文件」重算 `renderOverrides(...)`。
  {
    file: 'data/lift/overrides.json',
    from: '{\n  "_doc": "由 tools/lift.mjs 拥有',
    to: '{\n "_doc": "由 tools/lift.mjs 拥有',
    guard: 'tools/test/lift.test.mjs',
    what:
      '手改 overrides.json 一个字符（`_doc` 前少一个缩进空格）⇒ 不再是 `lift sync --write` 的逐字节输出 ' +
      '⇒ tools/test/lift.test.mjs 的逐字节断言红（字段级断言看不见这种漂移）',
  },

  // ── emulator-lift（★ 新命令类型：`buildDir` 指到它自己的 out/；判据在它自己的 CTest 里）──

  {
    file: 'apps/emulator-lift/src/runtime/shims.cpp',
    // ★ 2026-11-10 重定向（REQ-01M70KGDXSKDVK7MCJYFABXERH）：`shims.cpp` 割出去之后局部变量
    //   从 `def` 改成了 `local`（`const ShimDef local = …` 的栈上拷贝）⇒ 原 `from` 在现源码里 0 次。
    //   ★ 2026-11-23（shim-fast #2）：栈上拷贝改成 `ShimCallDef` POD 视图、变量名回到 `def` ⇒
    //   再次重定向。施加点仍是**同一处**（弹参字节数的唯一算法），守卫仍是 `shim-abi` 的 esp 平衡断言。
    from: '    call.stdcall_bytes = (def.conv == Conv::Stdcall) ? static_cast<std::uint32_t>(def.argc) * 4u : 0u;',
    to: '    call.stdcall_bytes = (def.conv == Conv::Stdcall) ? 0u : 0u;',
    guard: 'ctest:shim-abi',
    ctest: 'shim-abi',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-abi',
    what: 'stdcall 不再弹参 ⇒ 栈每次调用涨 argc*4 ⇒ shim-abi 的 esp 平衡断言红',
  },

  {
    // ★ 代表"影片解码只认视频头、不被非 MP2 音频头否决"这一类错（缺陷现场 = 存档 010 → FIELD 点
    //   (540,450) 放 `MVS*.MPG`：视频是标准 MPEG-1 PS，音频不是 MP2 ⇒ pl_mpeg 的
    //   `plm_has_headers` 会把整部片判死 ⇒ dshow 渲染器没有输入 pin ⇒ 运行被结束）。
    //   2026-11-29 起这条退路分两支：Layer I（上面的 probe 分支，见下一条变异）与
    //   “只播视频”（这里的 else）。本条只拆 else ⇒ `movie-decoder` 的 Unsupported/video-only 断言红。
    file: 'apps/emulator-lift/src/runtime/video/movie_decoder.cpp',
    from: '                plm_set_audio_enabled(plm_, 0);\n                video_only_ = true;',
    to: '                setError(err, "变异：音频头不是 MP2（或 Layer I）时仍然整部片判死");\n                return false;',
    guard: 'ctest:movie-decoder',
    ctest: 'movie-decoder',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-movie-decoder',
    what: '影片解码拆掉 `plm_has_headers` 为假时的“只播视频”退路 ⇒ movie-decoder 的 Unsupported / video-only 断言红',
  },
  {
    // ★ 代表"Layer I 探测被拆掉"这一类错：`plm_has_headers` 为假时不再 probe `0xC0` 的 Layer I，
    //   而是直接落到“只播视频” ⇒ `movie-decoder` 的 Layer I 断言（info=Mpeg1Layer1 / nextAudio 有样本）红。
    file: 'apps/emulator-lift/src/runtime/video/movie_decoder.cpp',
    from: '            if (layer1::probe(bytes, size, &l1, &l1err) &&\n                layer1_audio_.open(bytes, size, &l1err)) {',
    to: '            if (false) {  // 变异：不再探测 Layer I',
    guard: 'ctest:movie-decoder',
    ctest: 'movie-decoder',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-movie-decoder',
    what: '影片解码不再探测 `0xC0` 的 MPEG-1 Layer I ⇒ 卡片影片被当成只播视频 ⇒ movie-decoder 的 Layer I 断言红',
  },


  {
    // ★ 代表"把续延桩 EA 写成字面量"这一类错（AOT 臂 `EnumSystemLocalesA` 的"续延桩不可调用"）：
    //   铺进 guest 栈的 EA 必须是**注册表发过号的桩 EA**（`ShimDef::stub_ea`，形状 = 桩页基 + 槽号*4）。
    //   写回字面量 `0x7FFEF000`（它在桩页 `[0x7FFE0000, 0x7FFE8000)` 之外）⇒ 解释器仍靠块缓存跑得通，
    //   而 AOT 臂没有块缓存、桩表又查不到它 ⇒ `locale_ext.cpp` 的 `enum-locales-no-cache` 当场红。
    file: 'apps/emulator-lift/src/shims/kernel32_string.cpp',
    from: '    const std::uint32_t cont_ea = cont != nullptr ? cont->stub_ea : 0u;',
    to: '    const std::uint32_t cont_ea = kCallbackContinuationEa;  // 变异：字面量（桩页外）',
    guard: 'ctest:locale-ext',
    ctest: 'locale-ext',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-locale-ext',
    what:
      '续延桩 EA 改回字面量 0x7FFEF000（在桩页之外）⇒ 无块缓存时桩表路由不到它 ⇒ locale-ext 的 ' +
      'enum-locales-no-cache（`cpu.cache == nullptr`）当场红；★ 解释器臂不会红（块缓存能装任意 EA）',
  },

  // ── 控制层端点（S0 传输 + S1 闸门/时钟；守卫 = `tests/control_endpoint.cpp`）──
  //   ★ 两条各代表一类"静默失效"：
  //     ① 暂停**不冻结 guest 时钟** ⇒ 暂停 2 s 后 guest 的 `timeGetTime` 跳 2000 ms
  //        （症状是超时/动画/帧率自适应随暂停漂 —— 不崩、不报错，只是读数不再可比）；
  //     ② 握手**不拒 `Origin`** ⇒ 任何网页都能连本机端点（安全边界，静默失守）。

  {
    // ★ S4（判据 13）代表 "resume 把暂停期间的 OS 输入当**刚发生**" 这一类错：
    //   暂停 = 完全停（不动 SDL）⇒ 10 s 的点击/拖动/关窗全排在队列里；resume 首轮排空时必须
    //   按 `event.common.timestamp` 丢掉"早于恢复时刻"的 OS 输入，并把暂停期间的关窗 / ESC
    //   当**宿主 stop**（⛔ 投 WM_CLOSE 进 guest ⇒ 这一轮被"用户暂停时点了下窗口"结束掉）。
    //   变异 = 分类器永远 Keep（阈值比较消失）⇒ `tests/present_window.cpp` 的三条断言红。
    file: 'apps/emulator-lift/src/runtime/present.h',
    from:
      'inline StaleEventAction classifyStaleEvent(HostEventClass cls, std::uint64_t timestamp_ns,\n' +
      '                                           std::uint64_t resume_ns) {\n' +
      '    if (resume_ns == 0 || timestamp_ns == 0 || timestamp_ns >= resume_ns) return StaleEventAction::Keep;',
    to:
      'inline StaleEventAction classifyStaleEvent(HostEventClass cls, std::uint64_t timestamp_ns,\n' +
      '                                           std::uint64_t resume_ns) {\n' +
      '    (void)cls; (void)timestamp_ns; (void)resume_ns;  // 变异：不按时间戳过滤\n' +
      '    return StaleEventAction::Keep;',
    guard: 'ctest:present-window',
    ctest: 'present-window',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-present-window',
    what:
      'resume 不再丢弃"暂停期间产生的 OS 输入"⇒ 陈旧 motion/button 被当成刚发生（present-window 的 ' +
      'queue==0 / buttons==0 断言红），陈旧关窗也不再当宿主 stop（stopRequested/controlStopReason 断言红）',
  },


  // ── AOT 臂的令牌 arm / disarm 与摘要读数（`REQ-01M7JFEA7J8AWQHPXTW6GB41H0`）──
  //   ★ 两条各钉一类**静默**失效：
  //     ① 删 `arm(...)` ⇒ `phase0Enabled()` 恒 false ⇒ 真跑用例的「恰好一行 `token     :`」落空；
  //     ② 删 `disarm()` ⇒ 收口后仍记账（进程退出前的十几毫秒里**不可观测**）⇒ 只有**形态**能钉住；
  //        ⛔ 别把这条说成运行期守卫（`tools/test/aot-token-shape.test.mjs` 的 @why 已标明）。
  {
    file: 'apps/emulator-lift/src/aot/aot_run.cpp',
    from: '    guestToken().arm(opts.profile);',
    to: '    // [变异] 删掉 AOT 的 arm 调用（phase0 关着）',
    guard: 'ctest:aot-token-summary',
    ctest: 'aot-token-summary',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-token-summary',
    what:
      'AOT 不再 `guestToken().arm(...)` ⇒ 违规计数整轮关着、摘要的 `token     :` 行不再出现 ⇒ ' +
      '`aot-token-summary` 的 profile 档（恰好一行 + 与解释器同形）当场红',
  },
  {
    file: 'apps/emulator-lift/src/aot/aot_run.cpp',
    from: '    guestToken().disarm();',
    to: '    // [变异] 删掉 AOT 的 disarm 调用（收口后仍记账）',
    guard: 'tools/test/aot-token-shape.test.mjs',
    what:
      'AOT 收口不再 `disarm()` ⇒ 之后的宿主析构 / 收尾仍记进本轮账（运行期不可观测）⇒ ' +
      '`aot-token-shape` 的 arm/disarm 成对断言当场红（★ 形态守卫，证明力弱）',
  },

  // ── 窗口 profile（`REQ-01M7JNX5MR7RWTBNBAE70PBCQP`；守卫 = `tests/aot_window_profile.cpp`）──
  //   ★ 代表"闭式里漏了一个桶"这一类静默失效：把 `shim` 从归一用的包络里去掉 ⇒
  //     归一后 `lift+boundary` 把 shim 那一份吞掉 ⇒ 表里各行百分比互相矛盾。
  //     ★ 变异落在 **`window_prof.cpp`**（闭式的唯一实现）而不是头：头被 `aot_host.h` 包含
  //     ⇒ 头里变异会重编整条 AOT 臂（实测一条 12 分钟）。搬成 TU 后这里只重编 1 个 TU。
  {
    file: 'apps/emulator-lift/src/aot/window_prof.cpp',
    from: '    double envelope = t.wall - t.shim - t.partial - t.instrument;',
    to: '    double envelope = t.wall - t.partial - t.instrument;  // 变异：漏掉 shim',
    guard: 'ctest:aot-window-profile',
    ctest: 'aot-window-profile',
    buildDir: 'apps/emulator-lift/out',
    // ★ 只重建守卫的 target（**CMake target 名带 `lift-` 前缀**，CTest 名没有）：
    //   runtime 是静态库 ⇒ 不带它的全量构建会把 15 MB 的 `emulator-lift-aot.exe` 重链两遍。
    //   安全性由「一轮结束的全量重建回基线」兜底（见 `finalizeBuildDirs`）。
    buildTarget: 'lift-aot-window-profile',
    what:
      '窗口的精确包络漏掉 `shim` ⇒ 归一后 `lift+boundary` 把 shim 那一份算进自己 ⇒ ' +
      '闭式（wall = lift+boundary+shim+partial+instrument）当场不成立',
  },

  // ── `--scale <auto|数值>` 的窗口尺寸公式（`src/runtime/window_scale.cpp`；守卫 = CTest `window-scale`）──
  //   故障形态：`round(1280×s)` / `round(720×s)` 退化成**截断**。这是最像"能跑"的破坏 ——
  //   1.5 / 1.25 这些乘积本来就是整数的档位**完全不变**（1280×1.5、720×1.5、720×1.25 都是整），
  //   只有 1.33 这类非整数倍率的客户区各少 1 px；画面照显、鼠标只有零点几像素偏移。
  //   ⇒ 判据必须是**公式**（`window-scale/fixed-sizes` 的 1.33 ⇒ 1702×958），
  //     ⛔ 不是"窗口建出来了"（那在截断档上照样成立，会假绿）。
  {
    file: 'apps/emulator-lift/src/runtime/window_scale.cpp',
    from: '    const double v = roundHalfAway(static_cast<double>(base) * scale);',
    to:
      '    const double v = static_cast<double>(static_cast<int>(static_cast<double>(base) * scale));  // 变异：截断',
    guard: 'ctest:window-scale',
    ctest: 'window-scale',
    buildDir: 'apps/emulator-lift/out',
    // ★ 只重建守卫的 target（runtime 是静态库 ⇒ 全量构建会把 15 MB 的 AOT 产品臂也重链，
    //   这对本判据没用）；安全性由「一轮结束的全量重建回基线」兜底（`finalizeBuildDirs`）。
    buildTarget: 'lift-window-scale',
    what:
      '窗口尺寸从四舍五入退化成截断 ⇒ 1.33 倍时客户区 1702×957（应 1702×958）⇒ ' +
      '`window-scale/fixed-sizes` 的 1.33 用例红；★ 1.5 / 1.25 的乘积是整数 ⇒ 只钉"窗口建出来了"会假绿',
  },

  // ── 动态 `GetProcAddress` 未登记名（`REQ-01M8X2NMZSH4WXAVBFPWRNCPME`；守卫 = CTest `user32-window`）──
  //   ★ 代表"动态导出补登记漏了一条"这一类**静默回落**：这 7 个名字原先不在 shim 注册表里 ⇒
  //     `GetProcAddress` 返回 0 + ERROR_PROC_NOT_FOUND(127)，而真机会成功（不是 loud trap）。
  //     `user32_window.cpp` 的 `registerUser32WindowShims` 删掉 MessageBoxW 的 `add` ⇒
  //     `dyn-getprocaddress`（要求非 0）与 `dyn-messageboxw`（真调用）一起红。
  //   ★ 同一条守卫也覆盖 quartz 的两个类型库失败码（改成 S_OK 会红）—— 只登记这一条代表。
  {
    file: 'apps/emulator-lift/src/shims/user32_window.cpp',
    from: '    s.add("user32", "MessageBoxW", Conv::Stdcall, 4, &shimMessageBoxW);',
    to: '    // 变异：MessageBoxW 未登记（动态导入静默回落 0 + 127）',
    guard: 'ctest:user32-window',
    ctest: 'user32-window',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-user32-window',
    what:
      '删掉 MessageBoxW 的显式登记 ⇒ `GetProcAddress` 回到 0 + 127、MessageBoxW 真调用拿不到实现 ' +
      '⇒ user32-window 的 dyn-getprocaddress / dyn-messageboxw 断言红（静默回落形状）',
  },

  // ── 🐞S2 `emu-ctl screenshot` 全黑（`REQ-01M7JAGEKMYWWQPMWGV01Y1FNQ`；守卫 = `tests/control_snapshot.cpp`）──
  //   ★ 代表"截图读的不是最后呈现的那一帧"这一类静默失效：
  //     present **不冻结** ⇒ `dumpLastFrame` 退回写现场后缓冲（下一帧的 Clear(0) 之后 = 全黑 = 本缺陷形态）。
  {
    file: 'apps/emulator-lift/src/runtime/present.cpp',
    from: '        freezePresentedFrame(arena, surface);',
    to: '        (void)0;  // 变异：不冻结',
    guard: 'ctest:lift-control-snapshot',
    ctest: 'lift-control-snapshot',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-control-snapshot',
    what:
      'present() 不再冻结该帧像素 ⇒ `dumpLastFrame` 退回写现场（已被清成 0 的后缓冲）⇒ ' +
      'lift-control-snapshot 的 `screenshot-freezes-frame` 在 `shot == ref`（与同帧 `--dump-frame` 参照逐字节相同）' +
      '与 `hash_still_matches` 断言上红；同帧 `--dump-frame` 仍绿 ⇒ 正是本单"同一帧 dump 正常、screenshot 全黑"的形状',
  },

  {
    // ★ S3（判据 3b）代表 "快照里混进了一个会自己走的数" 这一类错：
    //   `state_seq` 的语义是**客户端可见的暂停状态转移**（进入/离开各一次）；采样⛔ 不许自增。
    //   变异 = 已暂停态收到 `sample` 也走"进入暂停"分支（freeze + ++state_seq）⇒
    //   同一暂停点连采两次的 res 文本不再逐字节相同（3b 的机制面红）。
    file: 'apps/emulator-lift/src/runtime/control_ws.cpp',
    from:
      '            case ControlOp::Sample: {\n' +
      '                // ★ `sample` = **暂停（若未停）** + 一份 POD 快照（主线程填，控制线程只序列化）。\n' +
      '                if (!paused) {\n' +
      '                    if (ctx.clock != nullptr) ctx.clock->freeze();\n' +
      '                    paused = true;\n' +
      '                    paused_at = ctx.paused_at;\n' +
      '                    ++state_seq;\n' +
      '                }',
    to:
      '            case ControlOp::Sample: {\n' +
      '                // 变异：每次采样都当"进入暂停"（state_seq 自增 + 重冻时钟）\n' +
      '                {\n' +
      '                    if (ctx.clock != nullptr) ctx.clock->freeze();\n' +
      '                    paused = true;\n' +
      '                    paused_at = ctx.paused_at;\n' +
      '                    ++state_seq;\n' +
      '                }',
    guard: 'ctest:lift-control-endpoint',
    ctest: 'lift-control-endpoint',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-control-endpoint',
    what:
      '`sample` 每次自增 state_seq ⇒ 同一暂停点连采两次的 res 文本不同（判据 3b 的机制面：' +
      '`s1.text == s2.text` 断言红）；这会让"步进/快照可复现"静默失效',
  },


  {
    // ★ 代表 "shim 按**别的 API 版本的签名**读参" 这一类错（`REQ-01M780VKKRFHJEX6VM74DRCYBM`）：
    //   `IDirect3DDevice9::SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9*)` 被当成
    //   D3D8 的 `SetRenderTarget(IDirect3DSurface8* pRenderTarget, IDirect3DSurface8* pNewZStencil)`
    //   ⇒ 第 1 个实参（索引，恒 0）被当成表面、纹理表面被当成 zstencil ⇒ 目标恒为"后缓冲"，
    //   「渲染到纹理」的绑定**静默丢弃**（不报错：流水线早退 return S_OK；引擎的错误分支也没触发）
    //   ⇒ 存档缩略图 `SAVE00.STH` 全黑。
    //   守卫：`apps/emulator-lift/tests/d3d9.cpp` 的 `d3d9/offscreen-surface-rt-data`
    //   （纹理 RT `Clear` ⇒ `GetRenderTargetData` ⇒ 锁离屏表面读到 Clear 色；绑不上就红）。
    file: 'apps/emulator-lift/src/shims/d3d9.cpp',
    from:
      '    const std::uint32_t rt_index = call.u32(1);  // 第 2 实参 = DWORD RenderTargetIndex（⛔ 不是 surface）\n' +
      '    const std::uint32_t target = call.u32(2);    // 第 3 实参 = IDirect3DSurface9* pRenderTarget',
    to: '    const std::uint32_t rt_index = 0u;\n    const std::uint32_t target = call.u32(1);',
    guard: 'ctest:d3d9',
    ctest: 'd3d9',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9',
    what:
      'SetRenderTarget 按 D3D8 的签名读参（第 1 个实参当成 pRenderTarget）⇒ 纹理 RT 的绑定退化成' +
      '"绑后缓冲"、像素仍为 0 ⇒ d3d9/offscreen-surface-rt-data 的逐像素断言当场红',
  },


  {
    // ★ 代表 "每线程一份的 x87 异常位挂账被退回**进程级共享**"这一类错
    //   （`REQ-01M76ZHN9V2WNCYT1ACJDJ94CW`）：`fpu_bridge.cpp` 的 `g_x87_flags` 去掉 `thread_local`
    //   ⇒ 它是模块级变量，而 `x87TakeExceptionFlags()` 是"读 + 清"的读改写
    //   ⇒ 音频 feeder（第二条 guest 执行流）与主线程互相偷 / 串 x87 状态字的异常位，
    //   PCM 段的"逐位一致"不成立。判据：`apps/emulator-lift/tests/fpu_thread.cpp` ——
    //   两条线程各 20000 轮，A 的 ZE（1/0）只许出现在 A、B 的 IE（sqrt(-1)）只许在 B（取到的标志里
    //   既不许缺自己的位、也不许有对方的位；另有单线程 sanity 钉住两条臂各自真的置位）。
    //   ★ 两条线程用 `std::barrier` **逐轮强制交错**（对齐开始 / 两边都已置位 / 两边都读完再进下一轮）
    //     ⇒ 共享态下"两家的位同时在场"由同步边保证，第一个 take 必读到对方的位、第二个必读到 0
    //     ⇒ **必然红**。⛔ 不要退回"只堆轮数"：复审实测旧版本在同一变异二进制上连跑 10 次有 1 次绿。
    //   ★ 2026-11-27 **重锚**：D49 后 x87 = `double`（`fpu_bridge.cpp`），vendored
    //     `berkeley-softfloat` 已整条删除；旧施加点（`third_party/.../platform.h` 的 `THREAD_LOCAL`）
    //     当时就已与守卫**脱钩**（守卫读的是 `fpu_bridge.cpp` 自己那份 `thread_local`）。
    file: 'apps/emulator-lift/src/runtime/fpu_bridge.cpp',
    from: 'thread_local std::uint8_t g_x87_flags = 0;',
    to: 'std::uint8_t g_x87_flags = 0;',
    guard: 'ctest:fpu-thread-flags',
    ctest: 'fpu-thread-flags',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-fpu-thread',
    what:
      '`g_x87_flags` 去掉 `thread_local`（异常位挂账退回进程级共享）⇒ barrier 强制交错下两条线程的位同时在场 ' +
      '⇒ 一个 take 读到对方的位、另一个读到 0 ⇒ fpu-thread-flags 每次必红',
  },


  // ── 🗑 2026-11-13 删掉：`agerc-ui-state` ──
  //   它整条断言的是**我们 stub 的返回值**（真机语义相反，`BUG-14`）⇒ CTest 与变异条目一起删除。
  //   ⛔ 不要给它加回条目：指向已删 CTest 的条目只会被 `guardMissing` 记成"守卫不存在"。

  {
    // ★ 2026-11-13 **恢复**（原条目先随 `gdi-font-metrics-cache` 一起删过）：那条 CTest 已按
    //   `BUG-14` 删除（钉的是缓存键 / hit-miss 计数），但它的**真 GDI 合同**（换字号 / 换 bold ⇒
    //   度量必须变）搬进了 `gdi-font` 的 `metrics-size-change` / `metrics-bold-differs`。
    //   ⇒ 这处破坏**仍有守卫**：`gdi-font` 走的正是**生产** `FontEngine::metrics` 缓存
    //   （`gdiTextMetrics` → `fonts.metrics`），忽略缓存键 ⇒ 20px 的度量被复用给 28px / bold。
    //   ⛔ 旧注释里"`gdi-font` 是 assets 档、不经过缓存键"是**错的**：assets 只决定它注册与否
    //   （宿主字体文件在不在），不改变它走的代码路径。
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: '    const auto cached = impl_->metrics_cache.find(key);',
    to:
      '    // 变异：忽略键 —— 恒返回表里第一条\n' +
      '    const auto cached = impl_->metrics_cache.empty() ? impl_->metrics_cache.end() : impl_->metrics_cache.begin();',
    guard: 'ctest:gdi-font',
    ctest: 'gdi-font',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi-font',
    what:
      '`metrics()` 的缓存忽略键（恒返回第一条）⇒ 小字号的度量复用给大字号 / bold 拿到常规那份 ⇒ ' +
      'gdi-font 的 `metrics-size-change` / `metrics-bold-differs` 当场红',
  },

  // ── 基线补偿：按像素字号表（同字号统一，⛔ 不做逐字型夹取；`REQ-01M7Q9C16JR9ATFJK11A873B26`）──
  //   ① 表值退化：`{16, 1}` → `{16, 2}`（小字号又吃回旧常量）⇒ 10px 注音的目标值从 1 变 2，
  //      origin_y 会越出行框顶 1px（真字体档的读数见 `docs/03-emulator/fonts.md` §3.1）。
  //      守卫选 **pure** 的 `tests/gdi.cpp#baseline-lift-table`：表是纯函数（只读 `fontConfig()`），
  //      不需要字体就能红 ⇒ 这一条不依赖任何资产。`from` 必须与 `font.h` 的表行逐字一致。
  {
    file: 'apps/emulator-lift/src/runtime/font.h',
    from: '    {16, 1},',
    to: '    {16, 2},',
    guard: 'ctest:gdi',
    ctest: 'gdi',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi',
    what:
      '按像素字号表的 baseline 目标值退化（`{16,1}` → `{16,2}`）⇒ 10px / 16px 的目标从 1 变 2 ⇒ ' +
      'gdi 的 `baseline-lift-table`（`L(10) == 1`、`L(16) == 1`）当场红',
  },

  //   ② 合成字形档偷吃补偿：`origin_y = black_box_y` 被写成 `black_box_y + 配置量` ⇒ 格式算术契约
  //      被视觉策略污染（`tests/gdi.cpp` 的 `gmptGlyphOrigin.y == 20 @20px` 是它的守卫）。
  //      `from` 必须与 `font.cpp` 的合成档那一行逐字一致。
  {
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: '    m.origin_y = m.black_box_y;',
    to: '    m.origin_y = m.black_box_y + fontConfig().baseline_lift;',
    guard: 'ctest:gdi',
    ctest: 'gdi',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi',
    what:
      '`syntheticMask` 的 origin_y 从 black_box_y 变成 black_box_y + 2（偷吃宿主补偿量）⇒ gdi 的 ' +
      'ggo-needed-and-metrics（gmptGlyphOrigin.y 必须是 20 @20px）当场红',
  },

  {
    // ★ 代表 "GDI `lfWidth` 又被忽略成 0" 这一类错（本片：真机 Amayui CN + lfWidth=-20 ⇒ 31px/字，
    //   我们固定 30px/字 ⇒ ADV 折行差 1 字）。破坏点 = 纯函数入口恒返回 base（lfWidth 不参与）。
    //   守卫选 **pure** 的 `font-width-scale`：不读字体、不依赖资产 ⇒ 任何机器都能红；
    //   资产臂（`gdi-width`）只补"真字体接线"的证据，⛔ 不拿它当唯一守卫（缺字体会 SKIP）。
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: '    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) return base;',
    to: '    return base;  // 变异：lfWidth 不再影响推进',
    guard: 'ctest:font-width-scale',
    ctest: 'font-width-scale',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-font-width-scale',
    what:
      '`fontWidthScaleValue` 恒返回 base（lfWidth 不参与）⇒ 30px 在 -20 下仍是 30（真机 31）⇒ ' +
      'font-width-scale 的 probe-table / rounding-and-clamp 当场红',
  },

  {
    // ★ 代表 "`tmAveCharWidth` 又退回 'M' 的 advance"（本片：真 GDI = OS/2 平均宽 19，'M' = 27）。
    //   引擎 `0x458C2B` 用 `lfWidth = -tmAveCharWidth` ⇒ 退回 27 会把 lfWidth 推成 -28，字距错位。
    //   守卫 = 资产档 `gdi-width`（① 直接断 tmAve == 19 且 ≠ 'M' 的 advance）。
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: "    out->ave_char_width = use_os2 ? ave : advanceOf(face, 'M');",
    to: "    out->ave_char_width = advanceOf(face, 'M');  // 变异：GDI 平均宽退回 'M'",
    guard: 'ctest:gdi-width',
    ctest: 'gdi-width',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi-width',
    what:
      "`computeFaceMetrics` 的 tmAveCharWidth 退回 'M' 的 advance（30px = 27，真 GDI = 19）⇒ " +
      'gdi-width 的 natural-ave-os2 当场红（19 → 27）',
  },

  {
    // ★ 代表 "字形的 lfWidth 缩放被跳过"（只缩推进不缩位图 = 字形重叠；完全不缩 = 折行差 1 字）。
    //   破坏点 = `gdiGlyph` 的缩放分支永远不进。
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: '    const bool scale_width = desc.width != 0 && !gdiHalfEmReferenceRequest(desc);',
    to: '    const bool scale_width = false;  // 变异：忽略 lfWidth',
    guard: 'ctest:gdi-width',
    ctest: 'gdi-width',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi-width',
    what:
      '`gdiGlyph` 不再按 `lfWidth` 缩放（advance/黑框/origin/位图都不变）⇒ gdi-width 的 ' +
      'lfwidth-scale-table（-20 要 31）与 guest-gdi-width（gmCellIncX 要 31）当场红',
  },

  {
    // ★ 代表 "点/线的 GPU 展开退化成零宽" 这一类错（`REQ-01M78BF1FNNH6K8N8GEY6GQYXX`）：
    //   把 1px 宽 quad 的**半宽**写成 0 ⇒ 每秒线展开出的两个三角形都退化成线（面积 0，被退化判据丢掉）
    //   ⇒ 线上一个像素都不写。守卫：`apps/emulator-lift/tests/gpu_batch.cpp` 的
    //   `gpu-batch/lines-points`（**真后端臂**，`--gpu`；没有 SDL_GPU 设备 ⇒ SKIP 77、记「不可判定」）。
    //   ★ 为什么不能拿 pure 的 `gpu-batch/lines-points-admission` 当守卫：它只数入队/顶点数，
    //     零宽的 quad 顶点数不变 ⇒ 它会**假绿**。像素才是这条的判据。
    file: 'apps/emulator-lift/src/runtime/d3d9_pipeline.cpp',
    from: '    constexpr double kExpandedLineHalfWidth = 0.5;  // 1px 宽 ⇒ 半宽 0.5px',
    to: '    constexpr double kExpandedLineHalfWidth = 0.0;  // 1px 宽 ⇒ 半宽 0.5px',
    guard: 'ctest:gpu-batch-barrier',
    ctest: 'gpu-batch-barrier',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpu-batch',
    what:
      '点/线展开的 quad 半宽写成 0 ⇒ 线上的三角形全部退化（0 像素）⇒ gpu-batch/lines-points 的' +
      '"线上非背景像素 >= 8" 当场红',
  },


  {
    // ★ 代表 "caps 又声明了本线只能**响亮拒绝**的能力" 这一类错（REQ-01M79PP97ZD65BJG9GMAJ08MJ3）。
    //   判据：`apps/emulator-lift/tests/d3d9.cpp` 的 `d3d9/caps-claims` ① —— LineCaps 声明 TEXTURE
    //   时，带纹理的线必须是 S_OK；实际是 `D3DERR_INVALIDCALL`（bit16 记账）⇒ 声明与行为对不上。
    file: 'apps/emulator-lift/src/runtime/d3d9.h',
    from: 'constexpr std::uint32_t kCapsLineClaim = 0x00000006u;',
    // ★ 0x06 = ZTEST|BLEND（ALPHACMP 未声明，见 REQ-01M7AZ65EAE7Q6STW2S0ZNXGM4）；
    //   变异多报 TEXTURE(0x01)|FOG(0x10) 两位 = 0x17，⛔ 不动 ALPHACMP（否则 ④ 也会红，
    //   这条变异要盯的是 ① 的"声明 ⇔ 行为"）。
    to: 'constexpr std::uint32_t kCapsLineClaim = 0x00000017u;',
    // ★ 像素见证随 CPU 光栅一起搬到了**真 GPU 臂**（`d3d9-gpu`）：这条守卫要真的画像素。
    guard: 'ctest:d3d9-gpu',
    ctest: 'd3d9-gpu',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9',
    what:
      'LineCaps 声明改回 0x17（多报 TEXTURE|FOG）⇒ 带纹理的线仍被 D3DERR_INVALIDCALL 拒绝 ⇒ ' +
      'd3d9/caps-claims ① 当场红',
  },


  {
    // ★ 代表 "guest 退出码映射被改成**透传**"这一类错（`REQ-01M7HP2YRZG222E0NE2H6MW6NK` 的
    //   纯函数面）：`exitCodeForGuestExit` 是解释器臂与 AOT 臂**共用**的那一份映射，现在住在
    //   `src/runtime/guest_exit.h`（AOT ⛔ 不 include `machine.h`，所以它必须自成一个纯头）。
    //   判据：`apps/emulator-lift/tests/guest_exit.cpp` —— 0 ⇒ 0；非 0（含 127/128/255/256/259/
    //   0x7FFFFFFF/0xFFFFFFFF）⇒ 2 且**不等于 n**。改成透传 ⇒ 1/3/... 落回自己 ⇒ 当场红。
    //   ★ 为什么变异点选这里（不是 `aot_main` 的接线）：纯用例够不到 AOT 的 e2e 退出码面
    //     （见该文件头的"弱守卫"说明），它能钉住的正是这条映射本身。
    file: 'apps/emulator-lift/src/runtime/guest_exit.h',
    from: '    return guest_exit_code == 0u ? 0 : 2;',
    to: '    return static_cast<int>(guest_exit_code & 0xFFu);',
    guard: 'ctest:lift-guest-exit',
    ctest: 'lift-guest-exit',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-guest-exit',
    what:
      'guest 退出码改成透传（非 0 ⇒ n 原值，不再压成 2）⇒ `lift-guest-exit` 的 nonzero 用例当场红',
  },

  {
    // ★ 代表 "`rep movs*` 快路径的**方向 × 重叠**闸门写反" 这一类错
    //   （REQ-01M75XK0XRTSWCZ4G8A5W2GW8）。
    //   判据：`apps/emulator-lift/tests/rep_bulk.cpp` 的 `diff/*` —— 同一份 guest 字节、`X86::rep_bulk`
    //   开/关两臂，比目标区逐字节 + ECX/ESI/EDI/EAX/EFLAGS + insns + `g_access`。
    //   闸门写反 ⇒ "逆向涂抹"（`DF=0 && dst>src` 重叠 / `DF=1 && dst<src` 重叠）也走 4 B 分块
    //   ⇒ 位移 1..size-1 的那几档被涂抹（实测首个差异落在目标区中段），且 hits/declines 互换。
    //   ★ 为什么挑这一条（而不是 committed / 64 位乘）：那两个闸门在 **guest 可见状态**上观察不到
    //     （放过去就是 fault / 读出界），只能靠 `repBulkPlan` 的直接断言抓；而"方向 × 重叠"是本单
    //     唯一会**静默改字节**的闸门，红的方向就是"两臂内存不同"。
    //   ★ 编号/落点说明：判据在 `tests/rep_bulk.cpp`，注册在 lift 的 CMakeLists 顶层（pure ⇒ 默认跑）。
    file: 'apps/emulator-lift/src/runtime/exec_string.cpp',
    from: '            const bool reverse = df ? (dlo < slo) : (dlo > slo);',
    to: '            const bool reverse = df ? (dlo > slo) : (dlo < slo);',
    guard: 'ctest:rep-bulk',
    ctest: 'rep-bulk',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-rep-bulk',
    what:
      '`rep movs*` 快路径的方向闸门写反（正/逆涂抹互换）⇒ 逆向重叠的 4 B 分块把源字节涂抹：' +
      'rep-bulk 的 diff 矩阵逐字节差分（34 例）与 hits/declines 断言当场红',
  },

  {
    // ★ 代表 "AOT 臂的 `rep movs*` / `rep stos*` 快路径**判定被用反**" 这一类错。
    //   判据：`apps/emulator-lift/tests/ops_diff.cpp` 的 5 条 `rep` 用例 —— `lift-gen` 生成的代码
    //   vs **逐元素**解释器臂（`rep_bulk = false`）逐位差分（8 GPR / EFLAGS / 自动目标区所在的内存
    //   窗口），**外加** lifted 臂上 `rep_bulk_hits` / `rep_bulk_declines` 的增量断言。
    //   判定用反 ⇒ 放行的类先被快路径整段搬完、**又**走一遍逐元素循环（寄存器被推进两次）⇒
    //   寄存器与目标区当场不同；被拦的类反过来"跳过"⇒ declines 断言也红。
    //   ★ 为什么挑这一条（而不是 `lift_rep_bulk` 里的 `kind` 映射）：判定是发射器唯一自己写的东西 ——
    //     闸门本身在 `rep_bulk.h`（已由上面那条 rep-bulk 条目钉住）。这条钉的是"AOT 居然**用了**
    //     那条闸门"，也就是本单的机制本身。
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '        add("br i1 " + handled + ", label %" + done + ", label %" + slow);',
    to: '        add("br i1 " + handled + ", label %" + slow + ", label %" + done);',
    guard: 'ctest:lift-ops-diff',
    ctest: 'lift-ops-diff',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ops-diff',
    what:
      'AOT 的 `rep movs*`/`rep stos*` 快路径判定写反（放行 ⇒ 逐元素臂、拒绝 ⇒ 跳过）⇒ 放行的类' +
      '被搬两遍：lift-ops-diff 的 5 条 rep 用例与 hits/declines 断言当场红',
  },


  // ★ 下面五条代表 `sub_42F560` 的**插入排序扫描段**（`0x42F5E0..0x42F6EB` ∪ 落位块
  //   `{0x42F783..0x42F793}`）的五类**静默错**。判据都在
  //   `apps/emulator-lift/tests/native_override_assets.cpp` 的 `sortseg/*`（真字节两臂：解释器 = 同一 EA
  //   的 oracle ⇒ 逐字节比 `A[]` + `cpu.insns` 精确相等 + `g_j`/`seed`/`ESP`/`EBP`/`ESI`），
  //   pure 档的四条闸门在 `tests/native_override.cpp` 的 `sortseg/*`。
  //   ★ 全部只让 **native 臂**分叉（解释器臂跑的是同一份真字节）⇒ 不依赖任何"当前数字"。
  //   ★ ⛔ 不要加"`j > p` → `j >= p`"：多写的那一次紧接着被 `A[p+1] = i` 覆盖、G6 又保证无别名
  //     ⇒ **结构上不可观察**（设计稿已立墓碑）。

  {
    file: 'apps/emulator-lift/src/shims/kernel32_bootstrap.cpp',
    from: '            wide.push_back(u);\n            i += static_cast<std::size_t>(n);',
    to: '            (void)u;\n            wide.push_back(static_cast<char16_t>(p[i]));\n            ++i;',
    guard: 'ctest:codepage',
    ctest: 'codepage',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-codepage',
    what: 'MultiByteToWideChar 退回逐字节直通（0x82A0 → U+0082 U+00A0）⇒ codepage 的 932 定点断言红',
  },


  {
    file: 'apps/emulator-lift/src/runtime/cp932.cpp',
    from: 'if (b0 < 0x80 || (b0 >= 0xA1 && b0 <= 0xDF) || b0 == 0x80 || b0 == 0xA0 || (b0 >= 0xFD)) {',
    to: 'if (b0 < 0x80) {',
    guard: 'ctest:strfmt',
    ctest: 'strfmt',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-strfmt',
    what: '半角片假名 / 8 个单字节例外不再走单字节表 ⇒ strfmt 的 CP932 定点断言红（说明那张表真的被用）',
  },


  {
    file: 'apps/emulator-lift/src/runtime/memory.cpp',
    from: '    return addr >= base && (addr - base) < GuestMemory::kSpace;',
    to: '    return true;  // 变异：永远当 guest fault',
    guard: 'ctest:fault-report',
    ctest: 'fault-report',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-fault-report',
    what: '归因恒为 guest ⇒ 宿主 AV 又被报成上一条 guest 访存（`access :` 行回来了）⇒ fault-report 红',
  },

  {
    // ★ 代表"fault 侧新读取绕过了 committed 保护"这一类错（在 fault 处理器里二次 fault
    //   = 把真正要看的现场覆盖掉，症状是新加的诊断行自己把进程打崩）：
    //   `readU32` 是 `fault_diag.cpp` 里**唯一**的 guest 读入口；去掉这里的 committed 判断，
    //   池基址指向未提交页时 `collectFaultDiag` 会直接解引用 ⇒ 平台 fault → `_Exit(3)`。
    //   守卫 `fault-diag` 的 `collector-committed-guard` 正用"未提交的池基址"钉这一点
    //   （⛔ 测试不制造真 AV：修好的实现只打"不可用（ptr 池基址未提交）"）。
    file: 'apps/emulator-lift/src/runtime/fault_diag.cpp',
    from: '    if (!mem.committed(a, 4u)) return false;',
    to: '    // 变异：去掉 fault 侧唯一的 committed 保护',
    guard: 'ctest:fault-diag',
    ctest: 'fault-diag',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-fault-diag',
    what:
      'fault 侧唯一的 guest 读入口不再判 committed ⇒ 池基址未提交时 collect 直接解引用 ⇒ ' +
      'fault-diag 的 collector-committed-guard 变成真 AV（_Exit(3)）⇒ 红',
  },


  {
    file: 'apps/emulator-lift/src/shims/kernel32_file.cpp',
    from: '    st->readable = want_read;  // ⛔ 不再有 "|| (!want_write)"：access=0 不授予读',
    to: '    st->readable = want_read || (!want_write);  // 变异：access=0 又按可读处理',
    guard: 'ctest:file-io',
    ctest: 'file-io',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-file-io',
    what: 'access=0 又按可读处理 ⇒ 只查属性的句柄能读 ⇒ file-io 的 access-zero-open 红',
  },

  {
    file: 'apps/emulator-lift/src/shims/kernel32_sync.cpp',
    from: '    if ((e->access & mask) != 0) return true;',
    to: '    if (true) return true;  // 变异：访问位检查失效',
    guard: 'ctest:sync-ext',
    ctest: 'sync-ext',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-sync-ext',
    what: '同步对象访问位检查失效 ⇒ 零访问位句柄也能改状态 ⇒ sync-ext 的 duplicate-access-and-pseudo 红',
  },


  {
    file: 'apps/emulator-lift/src/shims/kernel32_sync.cpp',
    from: '    shimAbort("kernel32", api,\n              "需要等待：hHandle=0x%08X 未 signaled，dwMilliseconds=%u（0x%08X）⇒ 本模拟器不阻塞；"\n              "请人工检查该调用场景并设计等待方案（SCOPE §1 等待条目）",\n              h, timeout, timeout);',
    to: '    return kWaitTimeout;  // 变异：退回 WAIT_TIMEOUT',
    guard: 'ctest:shims-core',
    ctest: 'shims-core',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shims-core',
    what: '未 signaled 的等待又静默返回 WAIT_TIMEOUT ⇒ shims-core 的 unsignaled-wait-traps 红（子进程没有 abort）',
  },


  {
    file: 'apps/emulator-lift/src/runtime/heap.cpp',
    // ★ `from` 必须**恰好出现一次**（`staticManifestCheck` 的 ③）：这条检查在 `GuestHeap::alloc`
    //   （`heap.cpp:80-82`）与 `GuestHeap::realloc`（`:172-174`）里是**同样两行**，只有第三行的
    //   报错文案不同 ⇒ 把第三行一起写进 `from` / `to` 才能把它钉在 `alloc` 上。
    //   （旧 `from` 只到 `{` ⇒ count==2，靠"alloc 在 realloc 前面"的行序侥幸打对。）
    from:
      '    const std::uint64_t need64 = static_cast<std::uint64_t>(bytes) + opt_.header;\n' +
      '    if (need64 > 0xFFFFFFFFull) {\n' +
      '        std::snprintf(last_error_, sizeof(last_error_), "guest 堆请求过大（%u 字节 + 块头）", bytes);',
    to:
      '    const std::uint32_t need64 = bytes + opt_.header;  // 变异：退回 32 位算\n' +
      '    if (false) {\n' +
      '        std::snprintf(last_error_, sizeof(last_error_), "guest 堆请求过大（%u 字节 + 块头）", bytes);',
    guard: 'ctest:memory-pages',
    ctest: 'memory-pages',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-memory-pages',
    what: '堆请求的 bytes+header 退回 32 位 ⇒ 0xFFFFFFF8 请求切出 size=0 的块并返回非空指针 ⇒ memory-pages 的 heap-request-overflow 红',
  },


  // ── D3D9 生命周期：**回收资格**不能来自"最近 init 的那台 Machine"（`activeMachine()`）──

  {
    file: 'apps/emulator-lift/src/runtime/decode.cpp',
    from: '    //   （machine.cpp 里 `left_block == false` 的续跑路径）。\n    return true;',
    to: '    //   （machine.cpp 里 `left_block == false` 的续跑路径）。\n    return false;  // 变异：长块分片当错误',
    guard: 'ctest:dispatch',
    ctest: 'dispatch',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-dispatch',
    what: '>256 条无控制流的直路又当成 DecodeError ⇒ dispatch 的 long-block-splits 红（语料里 0x415DF6 的 554 条块）',
  },


  {
    file: 'apps/emulator-lift/tests/decode_crosscheck.cpp',
    from: '            ++len_checked;\n            const std::uint32_t expect = e.next_ea - e.ea;',
    to: '            const std::uint32_t expect = e.next_ea - e.ea;  // 变异：不统计真正比过长度的行',
    guard: 'ctest:decode-crosscheck',
    ctest: 'decode-crosscheck',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-decode-crosscheck',
    what: 'A3 的 len_checked 不计数 ⇒ 断言 len_checked==checked 红（防止"只比助记符、不静默跳过长度"）',
  },


  {
    // ★ 2026-11-10 改形态 + 重定向（REQ-01M70KGDXSKDVK7MCJYFABXERH）：这条守的不变量已被
    //   **更细的守卫**取代。原片段 `if (copy && raw_end > img.bytes.size())` 是"只看要拷的字节"的
    //   旧口径，现源码里还有一条更严的（2026-11-05 加严）：节头**声明的整个 raw 区间**
    //   `raw_offset + raw_size` 必须落在文件里 —— `tests/pe_loader.cpp` 的 `raw-padding-beyond-eof`
    //   就是专为它加的用例（越界部分全在 VirtualSize 之后 ⇒ 旧口径静默接受）。
    //   ⇒ 施加点改到那条更严的判据，破坏形态是**退回旧口径**（把 `declared_end` 换成 `copy_end`）：
    //   语义上正是"越界只看要拷的字节"，`raw-padding-beyond-eof` 当场红。
    //   ⛔ 不改成 `if (false)`：那只是"判据整条消失"，而 `copy_end` 形态精确表达**退回旧口径**
    //   （image.cpp 353-362 的注释明令禁止的那件事），守卫红的方向才与这条 `what` 对得上。
    file: 'apps/emulator-lift/src/runtime/image.cpp',
    from: '        if (s.raw_size && declared_end > img.bytes.size()) {',
    to: '        if (s.raw_size && copy_end > img.bytes.size()) {  // 变异：退回"只看要拷的字节"的旧口径',
    guard: 'ctest:pe-loader',
    ctest: 'pe-loader',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-pe-loader',
    what: '节 raw 声明区间越过文件末尾又静默接受（退回"只看要拷的字节"）⇒ pe-loader 的 raw-padding-beyond-eof 红（半载入仍返回 true）',
  },


  // ── emulator-lift：本轮新落的 5 组守卫（input-injection / guest-token-stress /
  //    audio-device / gpu-batch-*）──
  //   ★ 它们都是**顶层无条件注册**的 CTest（判据 = 注册位置 ⇒ pure 档），所以 `buildDir`
  //     指到 `apps/emulator-lift/out`、`ctest` 名与 `apps/emulator-lift/CMakeLists.txt` 的
  //     `add_test(NAME …)` 逐字一致。
  {
    file: 'apps/emulator-lift/src/shims/user32_window.cpp',
    from:
      '    const std::uint32_t vk = call.u32(0) & 0xFFu;\n' +
      '    call.result = cpu.windows->keyDown(vk) ? 0x8000u : 0u;',
    to:
      '    const std::uint32_t vk = call.u32(0) & 0xFFu;\n' +
      '    (void)vk;\n' +
      '    call.result = 0u;  // 变异：恒报"未按下"（注入的键态读不到）',
    guard: 'ctest:input-injection',
    ctest: 'input-injection',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-input-injection',
    what:
      'GetAsyncKeyState 恒返回 0（丢掉 keyDown 的最高位）⇒ input-injection 的 ' +
      '`testEaxImm(0x8000)` 那几条当场红（注入路径的"按键真的被看见"没有别的判据）',
  },

  // ── 交互图的可选按钮词（图语法 `click <x> <y> [left|right]` / `click center [left|right]`）──

  {
    file: 'apps/emulator-lift/src/runtime/decode.cpp',
    from: '    if (sseMovsdByOperands(zi, zops, key)) {',
    to: '    if (false && sseMovsdByOperands(zi, zops, key)) {  // 变异：不按操作数形态分派',
    guard: 'ctest:conformance',
    ctest: 'conformance',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-conformance',
    what:
      '`F2 0F 10`（SSE2 标量 movsd）退回 `Op::Movs` ⇒ 静默按串操作执行（改 [edi] / 推进 esi·edi）；' +
      'conformance 的 `sse-movsd-*` 三条红',
  },


  {
    // ★ 2026-11-13：`conformance-rejects-hollow-case` 按**用途**回**默认档**（顶层无条件注册、
    //   `ENVIRONMENT LIFT_CONFORMANCE_SELFCHECK=1`；它是身份判据的负控、0.5 s、不需要安装树）
    //   ⇒ 默认 configure 下**就在注册表里**，所以**不带 `optInEnv`**（不再有 opt-in 的门）。
    //   它证明的是"**恒等判据真的会红**"（⛔ 不是判据恒假但一直绿）。
    file: 'apps/emulator-lift/tests/conformance.cpp',
    from: '    return r[lift::kEsp] == before.r[lift::kEsp] + 4u;',
    to: '    return r[lift::kEsp] == before.r[lift::kEsp];  // 变异：哨兵 ret 的栈效果没被排除',
    guard: 'ctest:conformance-rejects-hollow-case',
    ctest: 'conformance-rejects-hollow-case',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-conformance',
    what:
      '恒等判据退回"含哨兵 ret"的旧口径 ⇒ 空心夹具不再被判红（负控 CTest `conformance-rejects-hollow-case` 红）',
  },


  // ── `WindowManager` 的**主线程亲和性**（REQ-01M76SXW0Y3R8QX1F94AB85M9H 的 2026-11-12 裁决）──
  //   这不是令牌：wm 按 M0 的口径是**主线程独占宿主对象** ⇒ 判据是"谁在碰"，⛔ 不是"持不持牌"。
  //   破坏 = 删掉 `find`（非 const）入口的那一句检查点 ⇒ 非 owner 线程碰 wm 时不再记账。
  //   ★ `from` 必须带上函数签名：`host_window.cpp` 里 `checkMainThread("window.find")` 有**两处**
  //     （const / 非 const 两个 `find`），只拿那一行做锚会落在第一处、说不清删的是哪个入口。
  {
    file: 'apps/emulator-lift/src/runtime/host_window.cpp',
    from:
      'HostWindow* WindowManager::find(std::uint32_t hwnd) {\n' +
      '    checkMainThread("window.find");\n' +
      '    auto it = windows_.find(hwnd);',
    to:
      'HostWindow* WindowManager::find(std::uint32_t hwnd) {\n' +
      '    // 变异：删掉 find 入口的主线程检查点（wm 被非主线程访问时不再记账）\n' +
      '    auto it = windows_.find(hwnd);',
    guard: 'ctest:window-manager-token',
    ctest: 'window-manager-token',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-wm-token',
    what:
      '`WindowManager::find` 入口不再调 `checkMainThread("window.find")` ⇒ worker 线程碰 wm 时 ' +
      '`offThread()` 不涨、`firstOffThreadSite()` 仍是 nullptr ⇒ window-manager-token 的 ' +
      '`window-manager-token/off-thread-find` 红（`>=1` 与站点名两条同时失配）',
  },

  // ── 度量缓存的变异条目**已恢复并改指 `ctest:gdi-font`** ──
  //   见本清单上方 `gdi-font` 那一条（2026-11-13 复审：`gdi-font` 走的正是生产 `metrics()` 缓存）。

  // ── 缺字形判据：`FT_Get_Char_Index != 0`，⛔ 不是 `FT_Load_Char` 的返回值 ──────────────
  //   `REQ-01M79N1ZV391BCM7MYSKK0GVV0`：FreeType 对缺字**不报错** —— `FT_Get_Char_Index` 返回 0，
  //   `FT_Load_Char` 仍返回 0 并加载 glyph 0（`.notdef`）。判据退回 load 的返回值 ⇒ 主字体缺的
  //   U+E010（♡）被当成"有字形"，永远到不了游戏自带的 `AGE Extend` 后备 ⇒ 画 `.notdef` 实心块。
  {
    file: 'apps/emulator-lift/src/runtime/font.cpp',
    from: '    const bool primary_has_glyph = glyphIndexFor(*impl_, primary, 0, cp) != 0;',
    to:
      '    // 变异：判据改回 `FT_Load_Char` 的返回值（缺字它也返回成功）\n' +
      '    const bool primary_has_glyph = loadGlyphFor(*impl_, primary, 0, cp, size, bold, &m);',
    guard: 'ctest:gdi-font-fallback',
    ctest: 'gdi-font-fallback',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi-font-fallback',
    what:
      '缺字判据改成"load 成功" ⇒ 主 face 的 `.notdef` 被当成有字形（后备永远不被问）⇒ ' +
      'gdi-font-fallback 的 `fallback/mask` 红（期望后备的 mask，实际是 `.notdef` 的 1×1 / advance=3）',
  },

  // ── 缺陷的另一半：shim 必须把 guest 字节**交给引擎**（⛔ 不是只记日志 / 传空 bytes）────────
  //   `REQ-01M79N1ZV391BCM7MYSKK0GVV0`：`shimAddFontMemResourceEx` 若退回"只记日志 + 假句柄"，
  //   则 `addMemoryFont` 永远不被调用 ⇒ 引擎里没有后备字体 ⇒ U+E010 仍画 `.notdef`。
  //   ★ 这条必须由**经 shim** 的用例吃掉：pure 档与 assets「直接 `addMemoryFont`」两段都绕过
  //     shim，它们对这条变异**全绿** —— 那正是原缺陷形态复发不可见的原因。
  {
    file: 'apps/emulator-lift/src/shims/gdi32_font.cpp',
    from:
      '    const std::vector<std::uint8_t> bytes = call.bytes(0, size);\n' +
      '    std::string family;\n' +
      '    const std::uint32_t font_id =\n' +
      '        (cpu.fonts != nullptr) ? cpu.fonts->addMemoryFont(bytes.data(), bytes.size(), &family) : 0u;',
    to:
      '    // 变异：只记日志 + 假 id，**不把 guest 字节交给引擎**（原缺陷形态：丢字节）\n' +
      '    (void)call.bytes(0, size);  // 读了但丢掉\n' +
      '    std::string family = "AGE Extend";\n' +
      '    const std::uint32_t font_id = 1u;  // 假 id：引擎里并没有多任何内存字体',
    guard: 'ctest:gdi-font-fallback-assets',
    ctest: 'gdi-font-fallback-assets',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gdi-font-fallback',
    what:
      'shim 不再把 guest 字节交给 `addMemoryFont`（只记日志 + 假句柄）⇒ 引擎 `memoryFontCount()` ' +
      '仍是 0、U+E010 回 `.notdef` ⇒ gdi-font-fallback-assets 的 `shim/add-font-mem` 红',
  },

  {
    file: 'apps/emulator-lift/src/runtime/audio.cpp',
    from: '        std::memset(out.data(), 0, out.size());',
    to: '        // 变异：不覆盖最终交付缓冲（默认静音失效，音频原样送出）',
    guard: 'ctest:audio-device',
    ctest: 'audio-device',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-audio',
    what:
      '去掉最终交付缓冲那一次 `memset` ⇒ 默认静音失效（处理照跑、缓冲没被置 0）⇒ ' +
      'audio-device 的 `default-muted-delivery` 红（`muted_bytes=` 与 dump 的零值判据）',
  },

  // ── emulator-lift：A2 的"裸标识符必须诚实报 Unknown"（★ 假绿口子）──
  //   ★ 退回"裸标识符默认判数据" ⇒ 未映射的助记符（如 `cld`）被吞成数据行，
  //     于是"这条指令没被解出来"在 A2 的对账里**看不出来**（正是审计 T4 的假绿口子）。
  {
    file: 'apps/emulator-lift/src/runtime/mnemonics.cpp',
    from:
      '        //   裸标识符若不在助记符表里 ⇒ 诚实报 Unknown，让 A2 看见（审计 T4 的假绿口子）。\n' +
      '        return LstKind::Unknown;',
    to:
      '        //   裸标识符若不在助记符表里 ⇒ 诚实报 Unknown，让 A2 看见（审计 T4 的假绿口子）。\n' +
      '        return LstKind::DataOrPseudo;  // 变异：裸标识符默认判数据',
    guard: 'ctest:mnemonics',
    ctest: 'mnemonics',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-mnemonics',
    what: '裸标识符（如未映射的 `cld`）又默认判数据 ⇒ mnemonics 的 lst-classify 红（A2 的假绿口子回来了）',
  },


  // ── 对象表**代际**：陈旧持有者（缓存了 (EA, 代际)）不许打到"复用同一 EA"的新对象 ──
  //   （REQ-01M6X4NFHCW1Y6YDJ4DYFA92PS）两条变异分别短路两处消费点，判据各在同名 CTest 里。
  {
    file: 'apps/emulator-lift/src/runtime/com.cpp',
    from: '    if (expect_generation != 0 && it->second.generation != expect_generation) {',
    to: '    if (false && expect_generation != 0 && it->second.generation != expect_generation) {  // 变异：短路代际校验',
    guard: 'ctest:mechanism',
    ctest: 'mechanism',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-mechanism',
    what:
      '`releaseIf` 不再校验代际（按 EA 直接减引用）⇒ 陈旧持有者会把**复用同一 EA 的新对象**Release 掉 ⇒ ' +
      'mechanism 的 com-generation-stale-holder 红（新对象的 refcount / 对象表项被减）',
  },

  // ---- C1 性能修（2026-11-20）：每 (iface, methods) 一份 COM 槽计划缓存 ----
  // ★ 为什么这条值得一条变异：命中路径是**新增的第二条建对象路径**。它写 vtable 的那一行如果把
  //   每个槽都写成 slot 0 的 stub，对象仍"建得出来"、guest 也仍能调 —— 但调用会**串到别的方法**
  //   上（静默行为错，不崩、不黑屏），与 `registerSlot` 的"同 stub 不同实现"校验要防的是同一类。
  // ★ 守卫在 `mechanism` 的 `com-slot-plan-hit-and-conflict`：同一张表建两个对象（都走命中路径）
  //   ⇒ vtable 的每个槽必须等于**已知 stub**（前序用例的 get/hole/add 桩）。
  //   ★ 变异后**两个对象**的每个槽都会变成 slot 0 的 stub ⇒ 本 case 自己就红（不再只靠前序
  //     `com-second-object-reuses-stubs`：那条比的是"两个对象互等"，同一个变异会让两者同样错）。
  {
    file: 'apps/emulator-lift/src/runtime/com.cpp',
    from: '            cpu.mem->wr32(vtable + slot * 4u, plan_it->second.stubs[slot]);',
    to: '            cpu.mem->wr32(vtable + slot * 4u, plan_it->second.stubs[0]);  // 变异：命中路径写错槽位',
    guard: 'ctest:mechanism',
    ctest: 'mechanism',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-mechanism',
    what:
      'COM 槽计划**命中路径**把每个槽都写成 slot 0 的 stub（对象仍建得出来、guest 仍能调，但调用串线）' +
      '⇒ mechanism 的 `com-slot-plan-hit-and-conflict` 红（两个对象的 vtable 槽都与已知 stub 不符；' +
      '前序 `com-second-object-reuses-stubs` 也红）',
  },

  // ---- C6 性能修（2026-11-20）：`Vfs` 的读路径负缓存按影子代失效 ----
  // ★ 为什么这条值得一条变异：缓存的是**失败结论**（`[notfound]` / `[notdir]`）。影子写了一刀之后
  //   guest 再解析同一路径，旧条目若仍命中，引擎就会"自己刚写完的文件读不到"（静默行为错，
  //   不崩、不黑屏）。代号检查反了 = 新鲜条目被丢、**过期条目照答** —— 正是这条守卫要钉的形态。
  // ★ 守卫在 `file-path-ext` 的 `vfs-negative-cache-invalidated-by-create`：先解析不存在路径
  //   （负结论入缓存），在影子里创建它，再解析**必须找到**。
  {
    file: 'apps/emulator-lift/src/runtime/vfs.cpp',
    // ★ 2026-11-25（C8 正解析缓存）：正表的代号检查与负表**逐字相同**（`it->second.gen != path_cache_gen_`）
    //   ⇒ 只拿那一行当锚会出现两次（replace 只改第一处，对错取决于行序）⇒ 锚里带上它下面那句注释。
    from:
      '    if (it->second.gen != path_cache_gen_) {\n' +
      '        // 影子 / AppData 被改过 ⇒ 这条结论可能已经过期（⛔ 不拿旧结论回答）。\n',
    to:
      '    if (it->second.gen == path_cache_gen_) {  // 变异：代号检查反了 ⇒ 过期条目照样命中\n' +
      '        // 影子 / AppData 被改过 ⇒ 这条结论可能已经过期（⛔ 不拿旧结论回答）。\n',
    guard: 'ctest:file-path-ext',
    ctest: 'file-path-ext',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-file-path-ext',
    what:
      'Vfs 负缓存的**代号检查反了** ⇒ 影子写之后仍拿旧代条目回答（新建之后解析不到）' +
      '⇒ file-path-ext 的 `vfs-negative-cache-invalidated-by-create` 红',
  },


  // ── emulator-lift：时间线的**效果级判据**不许恒真 ─────────────────────────────────────
  //   ★ "先判满足"的短路：任何观测窗在第一个块边界就"看到变化"⇒ `not-changed` / `unclosed`
  //     两例都再也不会失败 ⇒ input-expect 当场红。
  //   ★ 用**运行时恒真**（`sampleCount() >= samples_at_start`，单调计数）而不是 `if (true)`：
  //     `/W4 /WX` 下 C4127（条件恒真）会让"变异体编译失败"，harness 记的是"无法判定"不是红。
  //   ★ `w` 在后面还要用（ok 日志），所以不需要 `(void)w;`；也不新增任何未用局部量。
  {
    file: 'apps/emulator-lift/src/runtime/machine.cpp',
    from: '        if (sampler_.changeCount() > w.changes_at_start) {',
    to:
      '        if (sampler_.sampleCount() >= w.samples_at_start) {  ' +
      '// 变异：任何窗都立即算"看到变化"',
    guard: 'ctest:input-expect',
    ctest: 'input-expect',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-input-expect',
    what:
      '观测窗恒判"已变化" ⇒ input-expect 的 expect-change-not-changed / expect-change-unclosed ' +
      '红（"动作没生效"这一类再也不会被抓住）',
  },

  // ── emulator-lift · D3D9 状态块（REQ-01M7372BPVGBD247KAGHB53YK7）────────────────────────
  //   缺陷形态（修前）：`IDirect3DStateBlock9` 的 Capture / Apply 直接返回 S_OK ⇒ 引擎每帧
  //   Live2D 的 `CreateStateBlock(D3DSBT_ALL) → draw → Apply → Release`（`.lst` 0x47843A–0x47847B）
  //   不还原 draw 里改的 FVF / 纹理绑定 / 渲染状态 / 变换，泄漏到后续 2D 绘制。
  //   变异 = 让 `applyStateBlock` 在写回之前返回（= 修前的"空转"形状）。
  //   ★ 用 `cpu.mem != nullptr`（成员指针、运行时恒真）而不是 `if (false)`：本工程 /W4 /WX，
  //     编译期常量条件会变成"构建失败"（记成不可判定）而不是"守卫红了"。
  //   ★ 判据：`tests/d3d9.cpp` 的 `d3d9/stateblock-capture-apply` —— 实测 **24 条红**（渲染状态 ×2 /
  //     纹理 / FVF / 变换 / 采样器 / 纹理级 / 视口 / 裁剪矩形，在"建块"与"Capture"两段各来一遍，
  //     外加 PIXEL 段的回滚断言）。⚠ 这一条**不覆盖**快照持引用那半（`sbHoldRefs` 的 addRef 在
  //     capture 里，Apply 短路碰不到它）—— 引用/生命周期由同一个用例的 ④ 段守，另见 §"引用"。


  // ── emulator-lift · marker 事件源（`TriggerKind::Marker`）──


  // ── emulator-lift · DDraw surface 销毁路径的 arena **回收判据** ──
  //   缺陷形态（REQ-01M6ZY8SZRR3KA92ZC9QBNQ349）：销毁路径"arena 该不该回收"的判据曾取进程级
  //   `activeMachine()` ⇒ 判据一失败（另一台 Machine 抢过 g_active / 上一台已析构），那块 arena 就
  //   **永久没有回收入口**（magic 已先被清，谁也再进不了 destroySurfaceState）。
  //   2026-11-14 的 shim/Machine 解耦把归属换成 `hostOf(cpu)`（+ `HostServices::ownsCpu`）⇒
  //   **"换回 activeMachine()"这个旧变异已无法表达**：`machine.h` 不在本 TU 的 include 图里，
  //   块作用域声明又会落进 `lift::ddraw`（链接失败）—— 2026-11-15 两种写法都实测为构建失败
  //   （= 工具记「无法判定」，等于没验）。
  //   ★ 同一轮还**证伪了"弱化回只判非空"这个方向**：把 `requireMachine` 的 `ownsCpu` 判据去掉后
  //     `ctest:ddraw` 仍然**全绿** —— 没有任何 ddraw CTest 用 `X86` 副本调 ddraw 入口（F1 当时对
  //     feeder 副本的验证是一个**不入库的临时探针**，见 `.tmp/aot/f1/RESULT.md` §④），
  //     连 `surfaceLockCount` 那处 `ownsCpu` 也没有用例覆盖 ⇒ 那个方向今天一条守卫也红不了。
  //   ⇒ 本条目改为钉住这条用例**真正断言的那个不变量**：回收必须真的落到那块 arena 上
  //     （`surfaces().destroy(arena_ea)`，key = `[state+kSfArena]`）。变异 = 把 key 换成状态块 EA
  //     ⇒ 回收变成空操作（后果与缺陷形态逐字相同："arena 永久没有回收入口"）。
  //   ★ 实测（2026-11-15）：`ctest:ddraw` 退出码 8；只红 2 条断言、且**只**在
  //     `ddraw/release-owner-not-active`（:847 / :848 的 surfaceCount / bytesInUse）—— 其它 ddraw
  //     用例没有"回收之后回基线"的断言 ⇒ 这条变异唯一地由本用例抓住。
  //   ★ 不写 `if (false)` 那类短路：`/W4 /WX` 的 C4127 会把构建弄失败（会被记成"无法判定"）。
  {
    file: 'apps/emulator-lift/src/runtime/ddraw_surface.cpp',
    from: '            m->surfaces().destroy(arena_ea);\n',
    to:
      '            m->surfaces().destroy(state);  // 变异：回收 key 换成状态块 EA（≠ arena EA）' +
      ' ⇒ arena 永久漏\n',
    guard: 'ctest:ddraw',
    ctest: 'ddraw',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ddraw',
    what:
      'arena 回收打不到 arena（key 用状态块 EA，而不是 `[state+kSfArena]`）⇒ ddraw 的 ' +
      'release-owner-not-active 红（实测 2 条断言：arena 的 surfaceCount / bytesInUse 停在' +
      '"建完之后" ⇒ 协议上等于永久泄漏）',
  },

  // ── `RaiseException` / `RtlUnwind` 的派发（`REQ-01M708DF24KY0QZNEHY66S0HYW`）──
  //   ★ 这条钉的正是本单要消灭的病：**未处理异常静默收场**（= 修前那种"一抛就没人管、进程照常"）。
  //     `seh` 的 B 组断言"两层 record 都返 0 ⇒ reason == UnhandledException"；静默后理由变成
  //     `decode-error`（合成返回点不可解码）⇒ 当场红。⛔ 不用 `if (false)`：`return out` 精确表达
  //     "那一层派发被悄悄摘掉、没人往上报"。
  {
    file: 'apps/emulator-lift/src/runtime/seh.cpp',
    from:
      '                    levels_.clear();\n' +
      '                    pending_dispatch_ = false;\n' +
      '                    ++unhandled_;\n' +
      '                    return stop(out, why, buf);\n' +
      '                }\n' +
      '                continue;  // 去派发下一条',
    to:
      '                    levels_.clear();\n' +
      '                    pending_dispatch_ = false;\n' +
      '                    return out;  // 变异：未处理异常被悄悄摘掉（= 修前那种 no-op）\n' +
      '                }\n' +
      '                continue;  // 去派发下一条',
    guard: 'ctest:seh',
    ctest: 'seh',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-seh',
    what:
      '`fs:[0]` 链走到底时不再报 `StopReason::UnhandledException`，而是把那一层派发悄悄摘掉 ⇒ ' +
      '`seh` 的 B 组（两层 record 都返 0 必须非 ok 停机）红：理由变成 decode-error、' +
      '`unhandledCount()` 也停在 0（"异常没人接"重新变成静默继续）',
  },
  // ── `EXCEPTION_NONCONTINUABLE` + `disposition=1` ⇒ 响亮停（`REQ-01M72GAA7CVKBPP9QRT0PRPBTM`）──
  //   ★ 这条钉的正是缺陷单的现场：**非连续异常被 handler 要求继续执行时，本线照字面装载
  //     CONTEXT** ⇒ 回到 raise 的下一条 ⇒ 异常被静默丢弃（最后落进 `_Xout_of_range` 尾部的
  //     `int3`，报成误导性的"软件中断"）。变异 = 让新判据短路（= 修前形状）。
  //   ★ ⛔ 不写 `if (false)`：本工程 `/W4 /WX`，编译期恒假条件触发 C4127 ⇒ 变异体构建失败
  //     （会被记成"无法判定"而不是红）。`cpu.mem == nullptr` 在这里真的恒假（前面已用过 mem），
  //     但编译器证明不了 ⇒ 既不断言也不告警（同 d3dx9 那条变异的先例）。
  //   ★ 判据：`seh` 的 E 组（`E-noncontinuable-continue-is-loud`）—— 短路后理由不再是
  //     `noncontinuable-exception`，且 `after_ea` 被写成坏标记（异常被"继续"掉了）。
  {
    file: 'apps/emulator-lift/src/runtime/seh.cpp',
    from: '                    if ((rec_flags & kExceptionNonContinuable) != 0) {',
    to:
      '                    if ((rec_flags & kExceptionNonContinuable) != 0 && cpu.mem == nullptr) {  ' +
      '// 变异：NONCONTINUABLE 判据被短路（= 修前"照样装载 CONTEXT"）',
    guard: 'ctest:seh',
    ctest: 'seh',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-seh',
    what:
      '`EXCEPTION_NONCONTINUABLE` 上 handler 返回 `disposition=1` 又被当成"装载 CONTEXT 继续执行" ⇒ ' +
      '`seh` 的 E 组红：停因不再是 `noncontinuable-exception`（落到 decode-error / no-code），' +
      '`after_ea` 也被写成坏标记 —— 正是缺陷单里"异常被静默丢弃、最后报成软件中断"的前一步',
  },
  // ── emulator-lift · `D3DXCreateTextureFromFileInMemory` 的 **PNG 解码 + 上传** ──────────────
  //   缺陷形态（`REQ-01M738VYG0DP3TNJKYDSA49J7H`）：解码成功、但**不上传像素** ⇒ 回到修前的
  //   "只建不写"：三张 2048² Live2D 图集页（`texserial=21/22/23`）永远全 0，所有采样它们的
  //   固定功能批次不可见（父单 `REQ-01M735AWXRDZKCDT4124BCFF27` 的根因）。
  //   变异 = 让 `uploadRgbaToTexture` **根本不执行**：注入**运行时**恒假条件 `cpu.mem == nullptr`。
  //   ★ ⛔ 不写 `if (false)`：本工程 `/W4 /WX`，编译期恒假的条件会走 C4127 ⇒ 变异体构建失败 ⇒
  //     被记成"无法判定"而不是红。`cpu.mem == nullptr` 在这里真的恒假（前面已经解引用过），
  //     但编译器证明不了 ⇒ 既不断言也不告警。
  //   ★ ⛔ 也别把它写成 `!(cpu.mem == nullptr) && upload(...)`：那**仍然会调用** upload（只是布尔值
  //     取反），是一条**无效变异**（改了等于没改，会记成"守卫没红"）。
  //   判据：`tests/d3dx9.cpp` 的 `d3dx9/texture-from-memory-png` —— 逐像素（四角/中心/两个非角点）
  //   + `locks==1` / `write_version==version` / 写区 == 整幅 一起红（⛔ 不断言版本号的具体值）。
  {
    file: 'apps/emulator-lift/src/shims/d3dx9.cpp',
    from: '        if (!uploadRgbaToTexture(cpu, state, decoded, &upload_why)) {',
    to:
      '        if (cpu.mem == nullptr && !uploadRgbaToTexture(cpu, state, decoded, &upload_why)) {  ' +
      '// 变异：PNG 解码成功但不上传像素（回到修前的"只建不写"）\n',
    guard: 'ctest:d3dx9',
    ctest: 'd3dx9',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9',
    what:
      'PNG 解码成功但**不上传像素**（回到"只建不写"）⇒ `d3dx9/texture-from-memory-png` 红：' +
      '四角/中心/两个非角点的逐像素断言全红（期望 R=16x+8 / G=16y+8 / B=240-16x / A=8+32x 的 ' +
      '0xAARRGGBB，拿到全 0）、`locks` 期望 1 得 0、`write_version==version` 假、写区 (0,0,8,8) 全 0 ' +
      '—— 正是"建了但一个像素都没写进去"的缺陷形态',
  },

  {
    // ★ 代表 "mip 选级失效" 这一类错（REQ-01M73G2724479XAVS176WBZ65Q）：LOD 恒取 0
    //   ⇒ 缩小时仍只采 level 0 —— 那正是本单要修的那条保真偏离（"没有 mip 链"）。
    //   守卫：`apps/emulator-lift/tests/d3d9_mip.cpp` 的 `d3d9-mip/lod-levels`（1:1 / 2:1 / 4:1 的级号）。
    //   ★ 不用 `if (false)`：那会把"级号恒 0"写成"整条判据消失"；`lod * 0.0` 精确表达
    //     "LOD 丢了"，同时 `lod` / `levels` 两个参数都仍被使用（/W4 /WX 下无未用告警）。
    file: 'apps/emulator-lift/src/runtime/d3d9_pipeline.cpp',
    from: '    const double biased = std::floor(lod + 0.5);',
    to: '    const double biased = std::floor(lod * 0.0 + 0.5);',
    guard: 'ctest:d3d9-mip',
    ctest: 'd3d9-mip',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9-mip',
    what:
      'LOD 恒取 0（`mipLevelForLod` 的 `lod + 0.5` 变成 `lod*0.0 + 0.5`）⇒ 缩小时仍只采 level 0：' +
      'd3d9-mip 的 2:1 / 4:1 级号断言当场红（实测见 .tmp/reveq/REQ-01M73G2724479XAVS176WBZ65Q/report.md）',
  },



  {
    // ★ 代表"**每次换 target 都清深度**"这一类错（RTT 复审的"必须改 ②"）
    //   （`REQ-01M79MSMWGFEKF8J7C7VYWS4YP` 的新语义）：D3D9 的深度缓冲**属设备**、不随 color target
    //   变；旧行为在 `rasterPrepare` 换 target 时顺手把 `need_depth_clear_` 置位 ⇒ 同尺寸切 RT 也会
    //   把 A 写的深度清成 1.0：之后 z 更远的片元被错误接受（像素静默错，且三套旧 GPU 用例全绿）。
    //   守卫：`apps/emulator-lift/tests/gpu_batch.cpp` 的
    //   `d3d9p/depth-retained-across-target-switch`（A 写 z=0.5 ⇒ 切 B ⇒ z=0.7 必须被拒：B 仍是蓝；
    //   反向：显式 Clear(ZBUFFER) 后同一笔 z=0.7 必须画出来 ⇒ 排除"永远拒绝"的假绿）。
    //   ★ 变异 = 在 `destroyColorTarget()` 之后无条件置位（正是修前那一行的位置）。
    //     守卫在 `--gpu` 臂（`ctest:gpu-batch-barrier`）；无 GPU ⇒ SKIP 77 = 不可判定，⛔ 不是红。
    file: 'apps/emulator-lift/src/runtime/d3d9_gpu.cpp',
    from: '        destroyColorTarget();\n        width_ = width;',
    to:
      '        destroyColorTarget();\n' +
      '        need_depth_clear_ = true;  // 变异：换 target 就清深度（修前行为）\n' +
      '        width_ = width;',
    guard: 'ctest:gpu-batch-barrier',
    ctest: 'gpu-batch-barrier',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpu-batch',
    ctestTimeoutSec: 300,
    what:
      '换 target 无条件清深度 ⇒ A 写的 z=0.5 在切到 B 后被清成 1.0，B 上 z=0.7 的片元被错误接受 ' +
      '⇒ `d3d9p/depth-retained-across-target-switch` 的第一条断言（B 仍是清屏蓝）当场红',
  },



  // ── 光照材质来源：`D3DRS_COLORVERTEX=0` 必须让顶点色**不参与**
  //    （`REQ-01M7460MRJ6D82PWG6P6MX9WG9`）─────────────────────────────────────────────
  {
    // ★ 代表"COLORVERTEX 只存不读"这一类错（本单修前的形状：`transformVertex` 只按
    //   `DIFFUSEMATERIALSOURCE == 1` 乘顶点色，完全不看 141）。
    //   变异 = 把选择函数的 141 门控拆掉 ⇒ COLORVERTEX=0 时仍返回 COLOR1 的顶点色。
    //   ★ 不用 `if (true)`：本工程 /W4 /WX，编译期恒真条件会走 C4127 ⇒ 变异体构建失败
    //     （记成"不可判定"而不是红）。`material_rgba != nullptr` 是运行时条件、且 `color_vertex`
    //     仍被用到（不引入未使用参数告警）。
    //   守卫：`tests/d3d9_pipeline.cpp` 的 `d3d9p/material-source` ① —— COLORVERTEX=0 +
    //   DIFFUSEMATERIALSOURCE=COLOR1 必须回材质蓝；变异后拿到顶点红。
    file: 'apps/emulator-lift/src/runtime/d3d9_pipeline.cpp',
    from: '    if (color_vertex != 0u) {',
    to: '    if (material_rgba != nullptr && color_vertex + 1u != 0u) {  // 变异：COLORVERTEX 不再门控',
    guard: 'ctest:d3d9-pipeline',
    ctest: 'd3d9-pipeline',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9-pipeline',
    what:
      '材质来源选择不再看 `D3DRS_COLORVERTEX` ⇒ `COLORVERTEX=0` 时顶点色仍参与光照（本单缺陷形态）' +
      '⇒ `d3d9p/material-source` ① 红：期望材质蓝 (0,0,1,1)，实际拿到顶点红 (1,0,0,1)',
  },

  // ── 颜色目标的**唯一判据**：`colorTargetOfState` 恒回后缓冲
  //    （`REQ-01M79ZRTXJCG303FKVEBFMNFPJ`）───────────────────────────────────────────
  {
    // ★ 代表"两份判据一份规则"这一类错：`Clear` / `unlockRect` 已收口到 `colorTargetOfState`，
    //   但它自己若把 arena 恒置 0（后缓冲），纹理 RT 的 Draw 会画进后缓冲镜像。
    //   守卫：`gpu-batch-order` 的 `d3d9p/render-to-texture` —— `rasterTargetBase()` 必须是
    //   **纹理像素**（变异后是后缓冲像素 ⇒ 当场红）。
    file: 'apps/emulator-lift/src/runtime/d3d9_pipeline.cpp',
    from: '    out->arena = plGet(cpu, pipeline_state, kPlColorArena);',
    to: '    out->arena = 0u;  // 变异：颜色目标恒回后缓冲（旁路判据）',
    guard: 'ctest:gpu-batch-order',
    ctest: 'gpu-batch-order',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpu-batch',
    what:
      '`colorTargetOfState` 的 arena 恒为 0（后缓冲）⇒ 绑定纹理 RT 的 Draw 把目标身份判成后缓冲 ' +
      '⇒ `d3d9p/render-to-texture` 的 `gpu_base == tex_pixels` 红（像素静默写错 surface）',
  },


  {
    // ★ 代表"**无 GPU 时又静默降级**"这一类错（`REQ-01M78BF1FNNH6K8N8GEY6GQYXX`）：
    //   把启动期那道"没有 GPU ⇒ 退出 2 + 指路"改成恒不触发 ⇒ 子进程会继续走到"找不到执行源"
    //   （或真的开跑），stderr 里没有那句 GPU 拒绝文案。
    //   守卫：`lift/no-gpu-refuses-start`（`tests/gpu_batch.cpp` 的子进程臂；`SDL_VIDEODRIVER=dummy`
    //   强制"建不出 GPU device"，⛔ 不靠真拔显卡；后端在**执行源定位之前**建 ⇒ 不需要游戏资产）。
    //   ★ 2026-11-16 起该 CTest 的子进程实参是 **AOT 臂**（`$<TARGET_FILE:emulator-lift-aot>`）
    //   ⇒ 变异点必须跟着落到 AOT 入口的同一条判据上；指向 `main.cpp` 会变成
    //   "变异施加在解释器上、守卫跑 AOT" ⇒ 变异存活（这条自检就假绿了）。
    //   ★ 2026-12-03：入口整段抽到 `aot_app.cpp`（`runApp`）；`aot_main.cpp` 只剩瘦 `main`，
    //     所以变异点跟着落到 `aot_app.cpp`（⛔ 不要指回 aot_main.cpp —— 那会变成"行不存在"）。
    file: 'apps/emulator-lift/src/aot/aot_app.cpp',
    from: '        if (!ok || !sdl->rasterActive()) {',
    to: '        if (false) {',
    guard: 'ctest:lift/no-gpu-refuses-start',
    ctest: 'lift/no-gpu-refuses-start',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpu-batch',
    what:
      '无 GPU 时不再拒绝启动（改回静默继续）⇒ 子进程 exit 2 的原因是"找不到执行源"而不是 GPU ' +
      '⇒ `lift/no-gpu-refuses-start`（AOT 臂）当场红',
  },


  // ── 新守卫：`add_test` 的 flag 必须在目标源文件里有分派（`cmake-test-entry`）─────────────
  //   故障形态：给 `add_test` 加一个目标不认识的 flag ⇒ 二进制跑默认套件、退出码 0 ⇒
  //   `ctest` 绿，但那条用例什么新东西都没断言（比红危险）。这里把 `gpu-batch-order`
  //   故意改成带一个不存在的 `--gpu-bogus`：源文件里没有它的字符串字面量 ⇒ 守卫必须红。
  {
    file: 'apps/emulator-lift/CMakeLists.txt',
    from: 'add_test(NAME gpu-batch-order COMMAND lift-gpu-batch)',
    to: 'add_test(NAME gpu-batch-order COMMAND lift-gpu-batch --gpu-bogus)',
    guard: 'tools/test/cmake-test-entry.test.mjs',
    what:
      '给 `gpu-batch-order` 的 add_test 加一个不存在的 `--gpu-bogus`（目标源文件没有字符串字面量）⇒ ' +
      'cmake-test-entry 必须点名 "add_test gpu-batch-order / flag --gpu-bogus / tests/gpu_batch.cpp 找不到" 并红',
  },

  // ── 脚本型 `add_test`（`COMMAND ${CMAKE_COMMAND} … -P <脚本>`）的被测 target 必须已注册 ──────
  //   故障形态：`-D<名>=$<TARGET_FILE:<target>>` 指向一个**不存在的 target**（target 改名 / 删了
  //   `add_executable` 却忘了同步这条），而脚本只拿到一个空路径 ⇒ 解析器若把"脚本型"当特例放过，
  //   就再也没有东西检查它断言的是哪个 target。判据必须**点名**那个未注册的 target，⛔ 不是跳过。
  //   ★ 这正是"解析不了 ⇒ 红"在脚本型上的等价物（与上一条的 flag 分派判据同一守卫、不同机制）。
  {
    file: 'apps/emulator-lift/CMakeLists.txt',
    from: '-DFIXTURE=$<TARGET_FILE:lift-host-depth>',
    to: '-DFIXTURE=$<TARGET_FILE:lift-host-depth-typo>',
    guard: 'tools/test/cmake-test-entry.test.mjs',
    what:
      '脚本型 add_test 的 `-DFIXTURE=$<TARGET_FILE:…>` 改成未注册的 `lift-host-depth-typo` ⇒ ' +
      'cmake-test-entry 的「每个 `$<TARGET_FILE:>` 的 target 都是已注册的 add_executable」判据必须点名 ' +
      '`lift-host-depth-typo` 并红（否则"脚本型"就成了"解析不了就放过"的后门）',
  },

  // ── `--cursor-warp`：宿主映射**忘了减 guest 窗口原点** ────────────────────────────────────
  //   代表这一类错：warp 的落点用 guest **屏幕**坐标当客户区坐标（少减 `primaryWindow()` 的 x/y）。
  //   ★ 这种错在 `win.x == win.y == 0` 的全屏式窗口上**完全看不见**（引擎那两处"屏幕中心"调用点后面
  //     紧接 `SetWindowPos(hwnd,-1,0,0,0,0,3)`）⇒ 只能靠非零窗口原点的守卫抓。
  //   判据：`apps/emulator-lift/tests/cursor_warp.cpp` 的
  //     · `cursor-warp/on-calls-once-with-client-coords`（窗口 (100,50)，期望 warp 收到 (220,190)）
  //     · `cursor-warp/no-clamp`（期望 (-105,850)）
  //   两处都会红。★ `from` 是**落地后实际的代码字节**（4 空格缩进）。
  {
    file: 'apps/emulator-lift/src/shims/user32_input.cpp',
    from: '    wm->cursorClientPos(hwnd, &cx, &cy);',
    to: '    wm->getCursorPos(&cx, &cy);  // 变异：忘了减 guest 窗口原点',
    guard: 'ctest:cursor-warp',
    ctest: 'cursor-warp',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-cursor-warp',
    what:
      'SetCursorPos 的宿主映射忘了减 guest 窗口原点（把屏幕坐标当客户区坐标送进 warp）⇒ ' +
      'cursor-warp/on-calls-once-with-client-coords 期望 (220,190) 实际 (320,240)、no-clamp 期望 ' +
      '(-105,850) 实际 (-5,900) ⇒ 当场红',
  },

  // ── AOT 臂：`--cursor-warp` **没进 `present_window_flag`** ────────────────────────────────
  //   故障形态 = 解析了 flag、也送进了 `SdlWindowOptions`，但**漏了**"它算窗口参数"这一格
  //   ⇒ `--cursor-warp --present headless` 不再被 headless 闸门拒绝（静默走到建窗口 / 找执行源），
  //   用户看到的还是"给了也没用"。★ 这是本单最轻的漏法：删掉 4 个字符即可，而且**没有任何**
  //   运行期症状（只在参数面）。
  //   判据：`tests/cli_aot_flags.cpp` 的 `headless-rejects-cursor-warp`（stderr 必须是
  //   "`--present headless` 不接受窗口参数（… --cursor-warp）"，⛔ 不含 `未知参数`）。
  //   ★ `from` 是**落地后实际的代码字节**（4 / 37 空格缩进，换行照源文件）。
  //   ★ S3：`--ui` 删除后 `present_window_flag` 只剩这一份（`!ui_script.empty()` 已随 CLI 入口删除）；
  //     2026-11-28 `--overlay` 也删除 ⇒ 变异仍只删 `|| cursor_warp` 一项（⛔ 不动 `ui_input`）。
  {
    // ★ 2026-12-03：入口整段抽到 `aot_app.cpp`（`runApp`）⇒ 变异点跟着落到那里。
    file: 'apps/emulator-lift/src/aot/aot_app.cpp',
    from:
      '    const bool present_window_flag = present_driver_set || present_vsync_set || present_hidden ||\n' +
      '                                     present_screenshot_set || cursor_warp || ui_input_set;',
    to:
      '    const bool present_window_flag = present_driver_set || present_vsync_set || present_hidden ||\n' +
      '                                     present_screenshot_set || ui_input_set;  // 变异：cursor_warp 不算窗口参数',
    guard: 'ctest:cli-aot-flags',
    ctest: 'cli-aot-flags',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-cli-aot-flags',
    what:
      '把 AOT 臂 `present_window_flag` 里的 `|| cursor_warp` 删掉 ⇒ `--cursor-warp --present headless` ' +
      '不再被 headless 闸门拒绝（stderr 变成"找不到执行源 / GPU 拒绝"）⇒ ' +
      'cli-aot-flags/headless-rejects-cursor-warp 的"不含未知参数 + 含 --present headless"当场红',
  },

  // ── advapi32 注册表：`RegOpenKeyExA` 的 `phkResult` 参数校验 ──────────────────────────────
  //   故障形态：把"`phkResult == NULL` ⇒ 87、不写内存"整段去掉，退回"`if (out)` 才写 + 恒 0"
  //   ⇒ 非法参数又被答成 `ERROR_SUCCESS`（这正是 REQ-01M7ATN3WPB14TVZJWZXTPQW3V 修掉的那条）。
  //   ★ 判据 = `tests/advapi32_registry.cpp` 的 `reg-open-null-phkresult`：
  //     期望 0x57 / LastError=0x57，变异后拿到 0 / 0 ⇒ 当场红。
  //   ★ `from` 是**落地后实际的代码字节**（两段一起换，才能让 NULL 既不写内存也不报 87）。
  {
    file: 'apps/emulator-lift/src/shims/advapi32_registry.cpp',
    from:
      '    const std::uint32_t out = call.u32(4);\n' +
      '    if (out == 0) {\n' +
      '        // 实测 87（Win11 x64 / P/Invoke）；参数非法路径**一个字节都不写**。\n' +
      '        cpu.shim.last_error = 87;  // ERROR_INVALID_PARAMETER\n' +
      '        shimLogWarn("advapi32", "RegOpenKeyExA",\n' +
      '                    "phkResult 为 NULL ⇒ ERROR_INVALID_PARAMETER(87)，不写任何内存"\n' +
      '                    "（实测 Win11 x64 / P/Invoke；文档只写 phkResult 是接收句柄的指针）");\n' +
      '        call.result = 87;\n' +
      '        return;\n' +
      '    }\n' +
      '    cpu.mem->wr32(out, kFakeKey);',
    to:
      '    const std::uint32_t out = call.u32(4);\n' +
      '    if (out) cpu.mem->wr32(out, kFakeKey);  // 变异：phkResult 校验整段去掉（NULL 又"成功"）',
    guard: 'ctest:advapi32-registry',
    ctest: 'advapi32-registry',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-advapi32-registry',
    what:
      '去掉 RegOpenKeyExA 的 phkResult 参数校验（退回"if (out) 才写 + 恒 ERROR_SUCCESS"）⇒ ' +
      'reg-open-null-phkresult 期望 0x00000057 实际 0x00000000、LastError 期望 0x57 实际 0 ⇒ 当场红',
  },

  // ── PeekMessage 过滤：不匹配的消息**必须留在队列里**（REQ-01M7ATQ4XWSKPW1CKXAHQKNSA2）──────
  //   故障形态 = 修前的"逐条取走不匹配的"（注释当时写"留在队列里会死循环"）：过滤命中之前先把
  //   队首那条 pop 掉 ⇒ guest 永远看不到它（静默丢消息）。变异保留"找第一条匹配的"骨架，只在
  //   遇到不匹配时 pop_front 再放弃 ⇒ 判据必须在**过滤那条**上红。
  //   ★ 判据：`tests/user32_window.cpp` 的
  //     · `peek-filter-keeps-messages`：队列里只有 hwnd=B 的消息，`PeekMessageA(hwnd=A)` 的 0
  //       能骗过第一条断言，但随后 `PeekMessageA(hwnd=B)` 拿到 0 ⇒ 红（消息被吞了）；
  //     · `peek-filter-range`：队首在范围外、第二条在范围内 ⇒ 变异先把队首吞掉，第一条断言就红。
  //   ★ `from` 是**落地后实际的代码字节**（4 / 8 空格缩进）。
  {
    file: 'apps/emulator-lift/src/runtime/host_window.cpp',
    from:
      '    for (auto it = queue_.begin(); it != queue_.end(); ++it) {\n' +
      '        if (pred && !pred(*it)) continue;\n' +
      '        if (out) *out = *it;\n' +
      '        if (remove) queue_.erase(it);\n' +
      '        return true;\n' +
      '    }',
    to:
      '    for (auto it = queue_.begin(); it != queue_.end(); ++it) {\n' +
      '        if (pred && !pred(*it)) {\n' +
      '            if (remove) queue_.pop_front();  // 变异：过滤不匹配也 pop（旧实现的"吞消息"）\n' +
      '            break;\n' +
      '        }\n' +
      '        if (out) *out = *it;\n' +
      '        if (remove) queue_.erase(it);\n' +
      '        return true;\n' +
      '    }',
    guard: 'ctest:user32-window',
    ctest: 'user32-window',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-user32-window',
    what:
      '`peekMatching` 遇到不匹配的消息也 `pop_front`（旧实现的"吞消息"）⇒ PeekMessage 过滤会静默丢消息：' +
      '`peek-filter-keeps-messages` 的第二次 Peek(hwnd=B) 拿到 0、`peek-filter-range` 第一条断言拿到 0 ⇒ 当场红',
  },

  // ── 归属判据 `HostServices::ownsCpu`：**恒真** = 只判 `host` 非空 ────────────────
  //   故障形态（F1 修掉的那个**静默**缺陷）：`AudioEngine` 的 feeder 持一份 `X86` 的**整份拷贝**
  //   （`audio.cpp` 的 `audio_cpu_ = *cpu_`）⇒ `host` / `machine` 两个指针被一并复制 ⇒
  //   "`host != nullptr`" 对这份**非主线程的私有副本**同样成立。7 处 ddraw / d3d9 / pipeline / sprite
  //   判据里凡是没有第二道门的，就靠 `host->ownsCpu(cpu)` 挡住它；而 `SurfaceArena` / `GpuRaster`
  //   都**没有锁** ⇒ 放行 = 真数据竞争，且**静默**（不崩、不报、偶发错像素 / 堆结构损坏）。
  //   守卫：`apps/emulator-lift/tests/host_services_owns_cpu.cpp`（CTest `lift-host-services-owns-cpu`）：
  //   ① 真 owner 的那份 cpu ⇒ `ownsCpu == true`；② `X86 copy = machine.cpu()` ⇒ `host` **非空**但
  //   `ownsCpu(copy) == false`；③ 真实入口 `ddraw::createSurfaceState`（第一句就是 `requireMachine`）
  //   对副本**拒绝**（返回 0）而对 owner 成功。
  //   ★ 变异形态**必须吃掉参数**（`(void)cpu; return true;`）：`emulator-lift-runtime` 是 `/W4 /WX`，
  //     裸 `return true;` 会因 `-Wunused-parameter` **编不过** ⇒ 那会被记成「不可判定（构建失败）」，
  //     而不是「守卫红了」（实测：`error: unused parameter 'cpu' [-Werror,-Wunused-parameter]`）。
  //   ⛔ 也不用 `if (false)`：`/W4 /WX` 的 C4127（条件恒真）同样让工具记「无法判定」。
  //   ★ `buildDir` = `apps/emulator-lift/out`（§12.3「构建树只有一个」）。原先写的是 `out-g2`
  //     ——"本轮自己的构建目录"—— 那棵树**早就不存在**了 ⇒ 这条只会永远记「不可判定（其它）」，
  //     一次也证明不了"守卫会红"。
  {
    file: 'apps/emulator-lift/src/runtime/machine.h',
    from: '    bool ownsCpu(const X86& cpu) const override { return &cpu_ == &cpu; }',
    to: '    bool ownsCpu(const X86& cpu) const override { (void)cpu; return true; }  // 变异：恒真（副本也能过）',
    guard: 'ctest:lift-host-services-owns-cpu',
    ctest: 'lift-host-services-owns-cpu',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-host-services-owns-cpu',
    what:
      '`Machine::ownsCpu` 恒真（归属判据退化成"只判 host 非空"）⇒ 音频 feeder 的私有 `X86` 副本也能过 ' +
      '⇒ `lift-host-services-owns-cpu` 当场红：② 的两条 `ownsCpu(copy)` 失败 + ③ 的真实入口真的给副本' +
      '建出了一块（返回非 0，而不是被拒的 0）',
  },
  // ---- S1/S3 性能修（2026-11-15）：桩 EA 解析 = 槽位索引表，**存 id 不存槽号** ----
  // ★ 为什么这条值得一条变异：`idForStub` 的返回值就是 `ShimRegistry::invokeById` 的键；把"槽号"
  //   当 id 是**最像对的**那种错（真机上 id 与槽常常恰好相等，夹具里才明显不等），后果是**调错
  //   shim**（静默行为错，不是崩溃）。守卫在 `apps/emulator-lift/tests/shim_stub_index.cpp`：
  //   ① 逐槽 `byStubEa` / `idForStub` 与"扫 defs_ 取第一条"的定义相同；② 已登记 shim 必须走索引
  //   （`stubIndexSlowPathHits` 不动）；③ 页外 / 页内未对齐 ⇒ null；④ addRuntime 追加后旧槽仍指向
  //   同一条（表里存 id / 下标，⛔ 不存 `ShimDef*`）。
  // ★ 用例里**先登记两条无桩的 `add`** ⇒ 桩 id(2,3,4) ≠ 槽号(0,1,2) ⇒ "槽号当 id"必然不等价。
  // ★ `buildDir` = `apps/emulator-lift/out`（§12.3）。原先写 `out-perf1`（那棵树已不存在 ⇒ 永远「不可判定」）。
  {
    file: 'apps/emulator-lift/src/runtime/shims.cpp',
    from: '    return d != nullptr ? d->id : 0u;',
    to: '    return d != nullptr ? static_cast<std::uint32_t>((ea - stubPage()) >> 2) : 0u;  // 变异：把槽号当 id',
    guard: 'ctest:lift-shim-stub-index',
    ctest: 'lift-shim-stub-index',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-stub-index',
    what:
      '`idForStub` 返回**槽号**而不是登记 id（本轮唯一的正确性约束就是"id = 注册序 ≠ 槽 = 发号序"）' +
      '⇒ `lift-shim-stub-index` 的逐槽等价当场红：`stub-index-every-slot` / `-after-growth` / ' +
      '`-direct-write` 里 `idForStub(ea)` 与 oracle 的 `def.id` 不相等',
  },
  // ---- `lift_one` 的 EA → Insn 解码缓存（2026-11-15）：**逐字节校验**是它唯一的正确性主张 ----
  // ★ 为什么这条值得一条变异：AOT 臂的 `lift_note_write` 是 **no-op**（`cpu.cache == nullptr`）
  //   ⇒ "guest 写代码页"没有任何钩子。解码缓存的逐字节比较是**这条缺口在解码层面唯一的自愈机制**；
  //   把它删掉（只按 EA 命中）⇒ guest 改了字节之后仍然执行**旧的** Insn（静默跑旧指令：不崩、
  //   不黑屏、`git diff` 也看不见）。
  // ★ 变异形态必须是"**没有**逐字节比较"而不是 `if (false)`：本工程 `/W4 /WX`，编译期恒假的条件
  //   （C4127 / `-Wunused-variable`）会让工具记「不可判定（构建失败）」而不是「守卫红了」。
  //   这里把 `same` 换成一个**运行时**恒真、编译器证明不了的量（`mem.committed(ea,1)` —— 进到这里
  //   之前已经要求过 `committed(ea, 15)`），并顺手删掉 `live`（否则它变成未使用变量）。
  // ★ 守卫：`apps/emulator-lift/tests/decode_cache.cpp`（CTest `lift-decode-cache`）的
  //   `smc-invalidate` 组 —— 改字节后仍命中 ⇒ `cache.invalidated` 停在 0，且返回的 Insn 是改前
  //   那一条（长度 5 / op=Mov / imm=0x12345678），而重新解码给的是长度 1 / op=Nop。
  // ★ `buildDir` = `apps/emulator-lift/out`（§12.3）。原先写 `out-liftone1`（那棵树已不存在 ⇒ 永远「不可判定」）。
  {
    file: 'apps/emulator-lift/src/runtime/decode_cache.cpp',
    from:
      '        const std::uint8_t* live = mem.host(ea);\n' +
      '        bool same = true;\n' +
      '        for (std::uint8_t i = 0; i < e.len; ++i) {\n' +
      '            if (live[i] != e.bytes[i]) {\n' +
      '                same = false;\n' +
      '                break;\n' +
      '            }\n' +
      '        }\n',
    to: '        bool same = mem.committed(ea, 1u);  // 变异：逐字节校验被删掉（只按 EA 命中 ⇒ 陈旧答案）\n',
    guard: 'ctest:lift-decode-cache',
    ctest: 'lift-decode-cache',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-decode-cache',
    what:
      '解码缓存命中时不再逐字节校验（只按 EA 命中）⇒ `lift-decode-cache` 的 `smc-invalidate` 红：' +
      '改字节后仍返回改前那条 Insn（长度 5 / op=Mov / imm=0x12345678），`invalidated` 停在 0 —— ' +
      '正是"AOT 臂没有 SMC 钩子"会退化成的那种静默跑旧代码',
  },  // ★ 代表 "x87 抬进 IR 之后**语义写错**"这一类错（检查点 2 / D49 的守卫 `lift-x87-diff`）。
  //   形态选 `fsubr` 的**操作数顺序**：它是"反向减法"（`ST(0) = mem/reg − ST(0)`），写反了
  //   仍然是一条合法的 `fsub`、仍然跑完不崩、300 帧的六项语义指纹也照旧**全绿**（实测：本轮
  //   把 `fsub`/`fsubr` 写反过，`tri` 只差 0.004%）—— 只有逐位差分能抓住它。
  //   判据：`tests/x87_diff.cpp` 的 `fsubr@00430AE6` 组 ⇒ `st(0)` 位型从 `BFF8…`（−1.5）变
  //   `3FF8…`（+1.5），且 guest 内存区随之不同。
  // ⚠ `buildDir` 写 `out`（§12.3：下一轮起唯一的树）。本轮（2026-11-15）实测用的是
  //   `out-d49`（同一份代码 + 同一条命令，红/绿都实测过），见 `.tmp/aot/decisions.md` D49 那条的追加。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '        case Op::Fsubr: r = bin("fsub", "double", b, a); break;\n',
    to: '        case Op::Fsubr: r = bin("fsub", "double", a, b); break;  // 变异：操作数顺序写反\n',
    guard: 'ctest:lift-x87-diff',
    ctest: 'lift-x87-diff',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-x87-diff',
    what:
      'x87 的 `fsubr` 操作数顺序写反（`b−a` → `a−b`）⇒ `lift-x87-diff` 的 `fsubr@00430AE6` 组红：' +
      '`st(0)` 位型 BFF8000000000000（−1.5）变 3FF8000000000000（+1.5），guest 内存区随之不同',
  },
  {
    // ★ 代表 "AOT 臂的逐帧 `[frame]` 读数从缺省档回来" 这一类错（2026-11-16 删 override / 收敛默认输出那轮）。
    //   守卫 `tools/test/aot-arm-shape.test.mjs` ② 的判据是：每条 `std::printf("[frame] …")` 必须落在
    //   `frame_log` / `prof_.on` 的条件里（同一行或前两行）。把闸门 `if (frame_log_on)` 换成 `if (true)`
    //   ⇒ 该 printf 与条件脱钩 ⇒ 缺省档每 Present 一行（300 帧 = 300 行）⇒ 守卫 ② 当场红。
    //   ⛔ 不改成"删掉 printf"：那是把读数整段删掉，守卫 ①（找不到 printf）也会红，但证明不了"闸门"这件事。
    file: 'apps/emulator-lift/src/aot/aot_run.cpp',
    from:
      '            if (frame_log_on) {\n' +
      '                std::printf("[frame] n=%llu hash=0x%016llX\\n", static_cast<unsigned long long>(n),',
    to:
      '            if (true) {  // 变异：逐帧 [frame] 的闸门去掉（缺省档每 Present 一行）\n' +
      '                std::printf("[frame] n=%llu hash=0x%016llX\\n", static_cast<unsigned long long>(n),',
    guard: 'tools/test/aot-arm-shape.test.mjs',
    what:
      '`[frame]` 逐帧 printf 的 `frame_log` 闸门被去掉（`if (frame_log_on)` → `if (true)`）⇒ ' +
      '缺省档每 Present 打一行（300 帧 = 300 行）⇒ aot-arm-shape ② 红：printf 不在 frame_log / prof_.on 条件里',
  },
  {
    // ★ 代表 "启动快照里的 guest 区域表从缺省档回来" 这一类错（2026-11-16 把区域表改 opt-in 那轮）。
    //   守卫 `tools/test/aot-arm-shape.test.mjs` ③ 的判据是**性质**：`regions   :` 与 `dumpRegions(`
    //   必须落在 `if (region_log) { … }` 的块**内**。把闸门换成 `if (true)` ⇒ 那两条打印不在
    //   任何 `region_log` 条件内 ⇒ 缺省档回到整块 28 行（`regions :` + 27 行段表）⇒ 守卫 ③ 当场红。
    //   ⛔ 不改"删掉这两条打印"：那样读数整段消失（丢判据面），证明不了"闸门"这件事。
    file: 'apps/emulator-lift/src/aot/aot_host.cpp',
    from:
      '    if (region_log) {\n' +
      '        std::fprintf(out, "regions   : %zu 段（committed=%llu 字节）\\n", mem_.regions().size(),',
    to:
      '    if (true) {  // 变异：区域表的 region_log 闸门去掉（缺省档打整块 28 行）\n' +
      '        std::fprintf(out, "regions   : %zu 段（committed=%llu 字节）\\n", mem_.regions().size(),',
    guard: 'tools/test/aot-arm-shape.test.mjs',
    what:
      '区域表 28 行的 `region_log` 闸门被去掉（`if (region_log)` → `if (true)`）⇒ 缺省档回到整块 28 行 ' +
      '（`regions   :` 1 行 + 27 行段表）⇒ aot-arm-shape ③ 红：那两条打印不在 `if (region_log)` 的块内',
  },

  // ── 输入投递层 S1（`REQ-01M7G7EMX3JR272D8FVM7JFY9D`；守卫 `tools/test/input-plan-shape.test.mjs`）──
  //   ★ 两条都只跑 `node --test`（⛔ 不加重建整棵树的 CTest 条目）：判据是**源码形态**，
  //     改一处文本就够 ⇒ 不需要 `buildDir` / `ctest`。
  //   ★ 2026-11-27（`REQ-01M875NDRETPPNN68VCE3VMCT1`）：旧的第三条（钉 `tests/input_plan.cpp` 的
  //     关系断言 / CTest `input-plan-read-points`）随 `--input-plan` 退役**已删**（守卫 ③ 一起删）。
  {
    // 守卫 ①：把"投递/推进"塞回 `Machine::run` 的块边界 `if`（= 用户点名的旧错误）。
    file: 'apps/emulator-lift/src/runtime/machine.cpp',
    from: '        if (harness_marker || harness_script) {\n',
    to:
      '        if (harness_marker || harness_script) {\n' +
      '            input::deliverLevel(*cpu_.windows, InputPoint::KeyLevel);  // 变异：块边界 pump 回来了\n',
    guard: 'tools/test/input-plan-shape.test.mjs',
    what:
      '在 `Machine::run` 的块边界 `if (harness_marker || harness_script)` 里塞一次 `input::deliverLevel(...)` ' +
      '⇒ 输入推进回到"每个基本块过一次"的老位置 ⇒ input-plan-shape ① 红（`input::` / `deliver(` 命中 ≠ 0）',
  },
  {
    // 守卫 ②：拿掉一个读点的投递入口 ⇒ "读输入态"谓词为真、"调了投递入口"为假（单边为真）。
    file: 'apps/emulator-lift/src/shims/user32_window.cpp',
    from: '    input::deliverLevel(*cpu.windows, InputPoint::KeyLevel);\n',
    to: '    // 变异：GetAsyncKeyState 的投递入口被拿掉（读点不再 flush-before-read）\n',
    guard: 'tools/test/input-plan-shape.test.mjs',
    what:
      '删掉 `shimGetAsyncKeyState` 的 `input::deliverLevel(...)` ⇒ 这条读点绕过投递层（"读影子键电平"=真，' +
      '"调了投递入口"=假）⇒ input-plan-shape ② 红并点名 `user32!GetAsyncKeyState`',
  },

  {
    // fixtures 目录白名单：**OS 元数据**必须放过（Finder 会在 `corpus/fixtures/` 里重新生成 `.DS_Store`）。
    //   ★ 判据改成恒 false ⇒ 点文件 / `Thumbs.db` / `desktop.ini` 重新撞穿白名单，
    //     macOS 上 `pnpm verify` 又 499/500（删文件只是当次止血，下一趟 Finder 就复发）。
    file: 'tools/lib/samples.mjs',
    from:
      "  if (FIXTURE_OS_METADATA_FILES.includes(base.toLowerCase())) return 'os-metadata';\n" +
      "  if (base.startsWith('.')) return 'os-metadata';\n",
    to: "  if (false) return 'os-metadata';  // 变异：忽略 OS 元数据的判据恒 false\n",
    guard: 'tools/test/fixtures.test.mjs',
    what:
      '把"忽略 OS 元数据"的判据改成恒 false ⇒ `.DS_Store` / `Thumbs.db` / `desktop.ini` / `._*` 又算未登记 ⇒ ' +
      '`fixtures.test.mjs` 的白名单单测红（macOS 上 Finder 一碰目录就重新生成 `.DS_Store` ⇒ pnpm verify 499/500 复发）',
  },

  // ── `emu-ctl` 客户端（`tools/lib/emu-ctl.mjs`；守卫 `tools/test/emu-ctl.test.mjs`）──
  //   ★ 判据 9c：端口被**别的服务**占着时，`list` 必须靠 `hello.nonce` 对不上判死。
  {
    file: 'tools/lib/emu-ctl.mjs',
    from:
      '  if (hello.nonce !== entry.nonce) return `hello.nonce 与端点文件不一致（${JSON.stringify(hello.nonce)} ≠ ${JSON.stringify(entry.nonce)}）`;',
    to: '  // 变异：不再校验 hello.nonce（陌生服务也能冒充本实例）\n',
    guard: 'tools/test/emu-ctl.test.mjs',
    what:
      '去掉 `hello.nonce` 与端点文件的同一性校验 ⇒ 端口被别的服务占着时 `list` 会把陌生服务当成 alive ' +
      '（判据 9c 的客户端面失效）⇒ emu-ctl.test 的 helloMismatch nonce 断言红',
  },
  //   ★ ⛔ 不猜：多个 alive 必须退出码 4 + 全部列出；这条变异让它"自动挑第一个"。
  {
    file: 'tools/lib/emu-ctl.mjs',
    from:
      '  const alive = all.filter((e) => e.alive === true);\n' +
      '  if (alive.length === 1) return { ok: true, entry: alive[0] };\n' +
      "  return { ok: false, code: EXIT.instance, reason: alive.length === 0 ? 'none' : 'multiple', entries: all, session: null };",
    to:
      '  const alive = all.filter((e) => e.alive === true);\n' +
      '  if (alive.length >= 1) return { ok: true, entry: alive[0] };  // 变异：自动挑第一个\n' +
      "  return { ok: false, code: EXIT.instance, reason: 'none', entries: all, session: null };",
    guard: 'tools/test/emu-ctl.test.mjs',
    what:
      '把"恰好一个 alive 才自动选中"改成"有 alive 就挑第一个" ⇒ 同 root 两个实例时 `sample` 不报退出码 4 ' +
      '（判据 11 的客户端面失效）⇒ emu-ctl.test 的 selectEntry multiple 断言红',
  },
  //   ★ 判据 9(b)：`gc` 只删 `ctl.<pid>.<nonce8>.json` —— 去掉文件名严格匹配 ⇒ `keep.txt` 也会被删。
  {
    file: 'tools/lib/emu-ctl.mjs',
    from: "  if (!CTL_NAME_RE.test(String(item?.name ?? ''))) return { action: 'keep', why: 'name_mismatch' };\n",
    to: '  // 变异：不再要求文件名严格匹配（keep.txt 也会被当成待删项）\n',
    guard: 'tools/test/emu-ctl.test.mjs',
    what:
      '去掉 `gc` 的"文件名严格匹配 ctl.<pid>.<8hex>.json"判据 ⇒ `keep.txt`（connect 失败 + pid 死了）' +
      '也会被删（判据 9b 的 keep.txt 失效）⇒ emu-ctl.test 的 gcDecision name_mismatch 断言红',
  },
  //   ★ `click` 的参考坐标必须在本地校验（服务端也会拒，但客户端先挡住 = 省一次往返）。
  {
    file: 'tools/lib/emu-ctl.mjs',
    from: '  if (!Number.isSafeInteger(n) || n < 0 || n > limit) {\n',
    to: '  if (false) {  // 变异：不校验 click 坐标上界\n',
    guard: 'tools/test/emu-ctl.test.mjs',
    what:
      '去掉 `click` 坐标的 0..1279 / 0..719 闭区间校验 ⇒ 越界坐标被放到线上（本应本地退出码 2）' +
      '⇒ emu-ctl.test 的 click 越界 argv 断言红',
  },
  // ── 清单自身的静态度量：`buildTarget` 必须等于 `add_test(NAME … COMMAND …)` 推出的 target ──
  //   ★ 破坏 = 让"应为 / 实为"的比较恒不成立 ⇒ 填错的 target 又能静默通过 `--list`，而那条变异跑起来
  //     只会记「不可判定（构建失败）」—— 与"`buildDir` 指向已删构建树"同一种失效（永远证明不了守卫会红）。
  //   判据 = `tools/test/mutate-static.test.mjs` e)（注入假清单 + 假 CMakeLists，⛔ 不真编 C++）。
  {
    file: 'tools/mutate-check.mjs',
    from: '            if (d.target !== m.buildTarget) {',
    to: '            if (false) {  // 变异：buildTarget 与 add_test 推出的 target 不再比较',
    guard: 'tools/test/mutate-static.test.mjs',
    what:
      '`buildTarget` 不再与 `add_test(NAME … COMMAND …)` 推出的 target 比较（恒不成立）⇒ 填错的 target 又能' +
      '静默通过 `--list`，而那条变异跑起来只会记「不可判定（构建失败）」⇒ mutate-static 的 buildTarget 用例红',
  },
  // ── AOT 音频接线 S0–S2（`REQ-01M7G7GPBG9BK2360WSG6DBFNP` 的派生；守卫 = `tests/aot_audio_flags.cpp`）──
  //   ★ 这一对代表"档位判定 / 参数面**静默**失效"这一类错：两者都不会崩、不会改指纹，
  //     只会让"以为有声"或"以为有仪表"变成假的。
  {
    // S1：合法值被解析成 Off ⇒ "认不出就当 off" 那类静默失效（`--audio sdl` 等于没给）。
    file: 'apps/emulator-lift/src/runtime/audio_policy.h',
    from: '    if (audioTextEquals(value, "sdl")) return {true, AudioMode::Sdl, nullptr};',
    to: '    if (audioTextEquals(value, "sdl")) return {true, AudioMode::Off, nullptr};  // 变异：认不出就当 off',
    guard: 'ctest:aot-audio-flags',
    ctest: 'aot-audio-flags',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-audio-flags',
    what:
      '`--audio sdl` 被解析成 `Off`（"认不出就当 off"）⇒ 用户以为开了真设备、其实整条音频是关的，' +
      '而**没有任何症状** ⇒ `aot-audio-flags` 的解析断言红',
  },
  {
    // S1（2026-11-22）：已移除的 `--audio virtual` 被**收回来** ⇒ 一个没有 feeder 线程的
    //   假产品态回来了，而且退出码是 0（用户/agent 会把它当"产品态音频"读读数）。
    file: 'apps/emulator-lift/src/runtime/audio_policy.h',
    from: '    if (audioTextEquals(value, "sdl")) return {true, AudioMode::Sdl, nullptr};',
    to:
      '    if (audioTextEquals(value, "virtual")) return {true, AudioMode::Off, nullptr};  // 变异：收回已移除的档位\n' +
      '    if (audioTextEquals(value, "sdl")) return {true, AudioMode::Sdl, nullptr};',
    guard: 'ctest:cli-aot-flags',
    ctest: 'cli-aot-flags',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-cli-aot-flags',
    what:
      '`--audio virtual` 又被 `parseAudioMode` 接受（档位当 off）⇒ 那个**没有 feeder 线程**的假产品态' +
      '回来了（exit 0）⇒ `cli-aot-flags` 的 `audio-virtual-rejected` 红（要 exit 2 + 点名 off / sdl）',
  },
  // ── D3DX surface 拷贝（SC0000 第 1 步；守卫 = `tests/d3dx9_load_surface.cpp`，CTest `d3dx9-load-surface`）──
  //   ★ 这三条代表同一类错：**"看起来拷了、其实错了"** —— 半开当闭区间（多拷一圈）、尺寸不等硬拷（内容错）、
  //     跨序不换 R/B（红蓝互换）。三者都不崩、不改指纹，只有逐像素断言能抓。
  //   ★ 三条都实测红过（2026-11-17，实现者报的 failures 数写在 `what` 里）。
  {
    file: 'apps/emulator-lift/src/runtime/d3d9.cpp',
    from:
      '        *r = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8));\n' +
      '        *b = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12));',
    to:
      '        *r = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8)) + 1;  // 变异：半开当闭区间\n' +
      '        *b = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12)) + 1;',
    guard: 'ctest:d3dx9-load-surface',
    ctest: 'd3dx9-load-surface',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-load-surface',
    what:
      'rect 的 right/bottom 各 +1（半开当闭区间）⇒ 3×2 变 4×3：`load-surface+rect-semantics` 的逐像素断言红' +
      '（实测 45 failures）',
  },
  {
    file: 'apps/emulator-lift/src/runtime/d3d9.cpp',
    from: '    if (sw != dw || sh != dh) {',
    to: '    if (cpu.mem == nullptr && (sw != dw || sh != dh)) {  // 变异：1:1 判据失效',
    guard: 'ctest:d3dx9-load-surface',
    ctest: 'd3dx9-load-surface',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-load-surface',
    what:
      '源/目标矩形尺寸不等不再拒绝（静默按左上角硬拷）⇒ `load-surface+one-to-one` 的"响亮停 + 目标一字节不变"红' +
      '（实测 4 failures）',
  },
  {
    file: 'apps/emulator-lift/src/runtime/d3d9.cpp',
    from:
      '        if (so != dow) {\n' +
      '            plan.byte_map[0] = 2u;\n' +
      '            plan.byte_map[2] = 0u;\n' +
      '        }',
    to:
      '        if (so != dow) {\n' +
      '            // 变异：跨序不换 R/B\n' +
      '            plan.byte_map[0] = 0u;\n' +
      '            plan.byte_map[2] = 2u;\n' +
      '        }',
    guard: 'ctest:d3dx9-load-surface',
    ctest: 'd3dx9-load-surface',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-load-surface',
    what:
      '32bpp 跨序（`{21,22}↔{32,33}`）不换 R/B ⇒ `load-surface+format-pairs` 的 swapRbPlan 断言红（实测 8 failures）',
  },
  // ── AOT 音频接线（`REQ-01M7K04EY6D3GQNB5DRWP0DYJ8` 洞 6；守卫 = `aot-audio-wiring`）──
  //   ★ 代表"**接线断了**"这类**自证式断言抓不到**的静默失效：`--sound` 从 CLI→引擎的路上被摘掉，
  //     而 `kAotSoundNotice` 那句 `muted=0` 照旧打印 —— 引擎其实是静音的。
  //   ★ 变异落在 `aot_app.cpp`（**产品 exe 的 TU**；2026-12-03 入口抽取后从 aot_main.cpp 搬来），
  //     守卫靠子进程跑那个 exe ⇒ `CMakeLists.txt` 里有
  //     `add_dependencies(lift-aot-audio-wiring emulator-lift-aot)`，
  //       否则 `--target <守卫>` 只重建守卫 exe、产品 exe 停在变异前 ⇒ **假绿**。
  {
    file: 'apps/emulator-lift/src/aot/aot_app.cpp',
    from: '    if (!host.configureAudio(audio_parse.mode, audio_dump, sound, &err)) {',
    to: '    if (!host.configureAudio(audio_parse.mode, audio_dump, /*变异：--sound 接线删掉*/ false, &err)) {',
    guard: 'ctest:aot-audio-wiring',
    ctest: 'aot-audio-wiring',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-audio-wiring',
    what:
      'AOT 臂 `--sound` 不进 `AudioEngine::configure`（传死 false）⇒ 摘要里 `audio : … muted=1`，' +
      '而 `kAotSoundNotice` 照旧声明 `muted=0` ⇒ `aot-audio-wiring` 的 `sound-dump` 红' +
      '（`dump-no-sound` 对照组仍绿 ⇒ 红的方向唯一）',
  },
  // ── S2 虚拟音频档的交付游标（`REQ-01M7K2J7FP60YHNGTEFR5EGGA7`）──
  //   ★ 判据：虚拟档的 `played_` 必须相对**这一轮引擎的起点**（`begin()` 记的 `origin_100ns_`），
  //     ⛔ 不是 `now100ns()` 的绝对值 —— AOT 的时钟是墙钟（`setRealTime(true)`）⇒ 绝对值 = **自开机**。
  //     退回绝对值 ⇒ `played_` 落在 8e10 量级 ⇒ 恒撞 `generateTo` 的越界门 ⇒ `mixed/pushed` 恒 0、
  //     dump 只有 44 B 头，而且**没有任何告警**（本单 S2 的原症状）。
  //   ★ 变异形态注意：删掉 `elapsed` 那行后 `origin_100ns_` 就只写不读 ⇒ clang 的
  //     `-Wunused-private-field`（`-Wall` 内）会把它算成未使用 ⇒ 编不过（工具会记「不可判定(构建失败)」）。
  //     所以用 `(void)origin_100ns_;` 保住一次读 —— 这是"运行时恒真"的形态，⛔ 不是 `if (false)`。
  //   守卫：`apps/emulator-lift/tests/audio.cpp` 的 `audio-device/epoch-relative-cursor`
  //   （注入"自开机 5 天 / 14 天"两档 raw ⇒ 游标必须都是 0.25 s 的 48000 B、dump 必须一致）。
  // ── spawn 产品 exe 的 `buildTarget` 必须有 `add_dependencies`（假绿面）─────────────
  //   ★ 代表"**变异施加了、但产品 exe 没重建**"这一类错（`REQ-01M7K2J7VXKJMK1BJ3H7YCVJFJ`）：
  //     守卫 spawn 产品 exe，`cmake --build --target <守卫>` 只重建守卫 exe ⇒ 守卫跑的是变异前的
  //     产品 exe ⇒ 变异看起来"没红"（与"`buildDir` 指向已删构建树"同一种**不可观测**失效）。
  //   判据 = `tools/test/mutate-static.test.mjs` h)（假 CMake + 假清单）与 i)（真 CMake 删掉那一行），
  //   ⛔ 不真编 C++。
  {
    file: 'tools/mutate-check.mjs',
    // ★ `from` 跨两行写：单行文本会在**本条目自己的字符串字面量**里再出现一次 ⇒ `--list` 报"出现 2 次"。
    // ★ `to` **原样保留 from 那两行**，只在前面插一句 early return ⇒ 变异施加后清单里的 `from` 仍在文件里
    //   （否则守卫红的原因是"清单过期"，不是"新检查被削弱" —— 那种红什么也证明不了）。
    from: '  const foreign = sp.targets.filter((t) => t !== buildTarget);\n' +
          '  if (foreign.length === 0) return { applicable: false }; // 自 spawn / 不 spawn ⇒ 不需要依赖',
    to: '  return { applicable: false };  // 变异：spawn 产品 exe 的条目一律当"判据不适用"\n' +
        '  const foreign = sp.targets.filter((t) => t !== buildTarget);\n' +
        '  if (foreign.length === 0) return { applicable: false }; // 自 spawn / 不 spawn ⇒ 不需要依赖',
    guard: 'tools/test/mutate-static.test.mjs',
    what:
      '不再要求 spawn 产品 exe 的条目有 `add_dependencies(<buildTarget> <产品 exe>)`（spawn 判据一律当"不适用"）⇒ ' +
      '`--target <守卫>` 只重建守卫 exe 时产品 exe 停在变异前，而 `--list` 看起来完全正常 ⇒ ' +
      'mutate-static 的 spawn 依赖用例（h) 的四条失配 / i) 的覆盖计数）红',
  },
  // ── AOT `.ll` 的 target 函数属性（守卫 = CTest `lift-aot-ir-target-attrs`）─────────────
  //   ★ 代表"**属性掉了，而构建与运行都完全正常**"这一类静默失效：LLVM 的 LTO 内联器
  //     `areInlineCompatible()` 比的是**函数属性**（callee 的 feature 必须是 caller 的子集）。
  //     生成物不挂 `#0` ⇒ 与运行库 TU 判不相容 ⇒ `lift_tick` / `lift_note_write` 一条都内联不进
  //     AOT（`.tmp/lto/report.md` §5.2/§5.3 的实测），而**没有任何东西会喊**：
  //     构建成功、产物正常、60 帧语义指纹逐位相同，只有 LTO 的收益静默消失。
  //   ★ 变异形态：属性组 `attributes #0 = {…}` **照旧发射**（`emitPrologue` 那半边不动），只把
  //     `define` 行的 ` #0` 摘掉 ⇒ 组还在、没人引用 ⇒ **IR 仍然合法可编**（实测 clang 接受未引用的
  //     属性组）⇒ 于是红的一定是 `--verify-ir-target` 的第 ② 条，⛔ 不是"构建失败"那种不可判定。
  //   ★ `buildTarget` **故意不填**（= 全量构建）：这条用例的判据读的是 `out/aot/*.ll`，而
  //     `.ll` 由 **`emulator-lift-aot`** 的 custom command 生成、`emulator-lift-gen` 只是它的
  //     `DEPENDS`。⇒ `--target emulator-lift-gen` 只重链工具、**不重新生成 `.ll`** ⇒ 守卫读到旧产物
  //     ⇒ **假绿**；而 `--target emulator-lift-aot` 虽正确，却在 `staticManifestCheck` 里过不了
  //     （那里要求 `buildTarget` == `add_test(NAME <x> COMMAND <y>)` 推出的 `<y>` = `emulator-lift-gen`）。
  //     全量构建是本仓唯一"既重建工具又重建产物"的口径，代价只是这一条多编几秒。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from:
      '    put("define i32 @" + genFunctionName(comp_.root) + "(ptr %st, ptr %mem, i32 %ea, ptr %cpu)" +\n' +
      '        (ir_target_.empty() ? "" : " #0") + " {\\n");',
    to:
      '    put("define i32 @" + genFunctionName(comp_.root) + "(ptr %st, ptr %mem, i32 %ea, ptr %cpu)" +\n' +
      '        (ir_target_.empty() ? "" : "") + " {\\n");  // 变异：define 行不再挂 #0',
    guard: 'ctest:lift-aot-ir-target-attrs',
    ctest: 'lift-aot-ir-target-attrs',
    buildDir: 'apps/emulator-lift/out',
    what:
      '`define i32 @lift_cc_*` 行不再挂 `#0`（属性组照旧发射但没人引用）⇒ 函数上没有 target-cpu / ' +
      'target-features ⇒ LTO 的 areInlineCompatible 与运行库 TU 判不相容 ⇒ lift_tick / lift_note_write ' +
      '静默不内联（构建成功、语义指纹相同 ⇒ 只有收益消失）⇒ lift-aot-ir-target-attrs 的第 ② 条红',
  },

  // ── 🐞SC0000 `local 9c = 6`（SBUNKI 确认框按钮宽 334，应 247；`REQ-…` 见 .tmp/sc0000/locale-diag.md）──
  //   ★ 两条根因各代表一类静默失效，**判据都是 SDM / 微软文档**（⛔ 不是"当前取值"）：
  //     ① `bt/bts/btr/btc` 的**内存形**位偏移被截成低 5 位（寄存器形语义）⇒ 客侧 `_strcspn`
  //        的 32 字节位图跳错槽 ⇒ `"japanese"` 被切成 `"japa"` ⇒ `_setlocale` 失败。
  //        解释器是语义真源，AOT 发射器必须与它逐位一致（两臂各一条变异、**各打各的守卫**）。
  //     ② `GetCPInfo` 的 `CPINFO::LeadByte` 写到 +4（文档是 +6）⇒ 0x81–0x9F 的前导字节整段丢
  //        ⇒ `_mbstrlen` 按字节数数 ⇒ 对话框宽度按 6 个字符算。
  {
    file: 'apps/emulator-lift/src/runtime/exec_integer.cpp',
    from:
      '                dst.mem.disp += static_cast<std::uint32_t>(slot * static_cast<std::int32_t>(size));',
    to: '                (void)slot;  // 变异：不修正 disp（= 旧的"截位"语义）',
    guard: 'ctest:conformance',
    ctest: 'conformance',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-conformance',
    what:
      '解释器去掉**内存形**的 `disp` 修正（位偏移又只取低 5 位）⇒ conformance 的 `bt-mem-hi-slot` / ' +
      '`bt-mem-low-bit-only` / `bts-mem-slot` / `btr-mem-slot` / `btc-mem-slot` / `bt-mem-word` 当场红 ' +
      '（每个都按 SDM 的"地址偏移"算好了期望位置，不是"某个数字"）',
  },
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '        mem_ea = bin("add", "i32", eaOf(in.op0().mem), delta);',
    to:
      '        mem_ea = bin("add", "i32", eaOf(in.op0().mem), bin("mul", "i32", delta, i32c(0u)));  // 变异：delta=0（= 旧的"截位"语义）',
    guard: 'ctest:lift-ops-diff',
    ctest: 'lift-ops-diff',
    buildDir: 'apps/emulator-lift/out',
    // ★ 只重建这个 target：`out/opsdiff/lift_aot.ll` 的 custom command 以 `emulator-lift-gen`
    //   为 DEPENDS ⇒ 重编工具 + 重新生成 IR + 重链守卫，一次做完（不碰 15 MB 的 AOT 产品臂）。
    buildTarget: 'lift-ops-diff',
    what:
      'AOT 发射器把内存形的地址增量折成 0（位偏移又只取低 5 位）⇒ `lift-ops-diff` 的 ' +
      '`bts@004F7C8D` / `bt@004F7CA8` 红（写入落在 `[esp+0]` 而不是 `[esp+12]`；`bt` 的位取值错 ⇒ ' +
      '块尾 `jae` 走另一条边 ⇒ 两臂的**下一条 EA** 不同）。★ 解释器臂不会红：语义真源是对的',
  },

  // ── D26 未对齐 imm32 扫描（`src/aot/closure_scan.h`；守卫 = `tests/closure_imm32.cpp`）──
  //   故障形态：把"任意偏移"退化成"4 字节对齐"（`++i` → `i += 4`）。这是**唯一的**静默失效点：
  //   扫描照跑、不报错，只是 `0x004F80E0` / `0x00513B90` / `0x0041389A` 三个入口不再进候选集
  //   ⇒ 派发表缺三行 ⇒ TITLE→Quit 又停在 `00513B90` / `0041389A`。
  //   判据：`tests/closure_imm32.cpp` 的 `closure-imm32/candidates`（候选集必须含这三个 EA）
  //   与 `closure-imm32/dispatch-table`（生成物必须含三行 `LIFT_AOT_ENTRY`）当场红。
  //   ★ `from` 是**落地后实际的代码字节**（8 空格缩进；`closure_scan.h` 里只出现一次）。
  {
    file: 'apps/emulator-lift/src/aot/closure_scan.h',
    from: '        for (std::uint64_t i = 0; i + 5 <= n; ++i) {',
    to:
      '        for (std::uint64_t i = 0; i + 5 <= n; i += 4) {  // 变异：只扫 4 字节对齐',
    guard: 'ctest:lift-closure-imm32',
    ctest: 'lift-closure-imm32',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-closure-imm32',
    what:
      '把未对齐 imm32 扫描退化成 4 字节对齐（`++i` → `i += 4`）⇒ 0x004F80E0 / 0x00513B90 / ' +
      '0x0041389A 的候选消失、派发表缺这三行 ⇒ `lift-closure-imm32` 当场红',
  },

  // ── GPU 路线 P0 · effect 资源读取器（`src/shims/d3dx9_effect.cpp`；守卫 = `tests/d3dx9_effect.cpp`）──
  //   故障形态：`findEntry` 的 id 偏一格（`id` → `id + 1`）。这是**最像"能跑"的**破坏：
  //   读取照样成功、目录树照样解析，只是取到的**是邻居的字节**（200 拿到 201 的 1077 B）。
  //   ⇒ 判据必须是**内容**（大小 + 首两字节 `//` + sha256），"读到了非空字节"永远发现不了它。

  // ⚠ P1 的那条变异（短路 `gpuEligible` 的 `effectDrawNotExecuted`）**已随 P1 的临时判据一起删除**：
  //   那个函数在 P2 不存在了 ⇒ 条目留着只会让 `--list` 的静态检查红（"from 片段已不存在"）。
  //   翻面后的两条在下（P2 的两条代表：**常量绑定** 与 **shader 算术**）。

  // ── GPU 路线 P2 ① · effect 的**常量表**没绑上（`src/shims/d3dx9_effect.cpp`）──
  //   故障形态：`effectDrawProgram` 把 `SetFloat("Alpha")` 的值丢成 0（`= value` → `= 0.0f`）。
  //   这是最像"能跑"的破坏：程序、纹理、UV、账本全对，只有 Alpha 恒 0 ⇒ 像素只是"颜色不对"。
  //   ⇒ 判据必须是**像素**（`fade-pixels` 的 Alpha=0.5/1 两档）与**常量表读数**（`effect-draw-recorded`）。
  {
    file: 'apps/emulator-lift/src/shims/d3dx9_effect.cpp',
    from: '        out->constants[constant_count] = value;',
    to: '        out->constants[constant_count] = 0.0f;  // 变异：常量没绑上（Alpha 恒 0）',
    guard: 'ctest:d3dx9-effect',
    ctest: 'd3dx9-effect',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-effect',
    what:
      'effect 的常量表不绑 `SetFloat` 的值（Alpha 恒 0）⇒ `d3dx9-effect` 的 fade-pixels 在 Alpha=0.5/1 ' +
      '两档像素上红、effect-draw-recorded 在 `constants[0]==0.5` 上红；★ 只断言"draw 成功了"会假绿',
  },

  // ── 3D P1 · `D3DXFrameFind` 的子树递归（`src/runtime/d3dx9_mesh.cpp`；守卫 = `tests/d3dx9_mesh.cpp`）──
  //   故障形态：兄弟链照走、`+0x4C` 子树递归被丢掉（"在整棵树里找"退化成"只扫一层"）。
  //   这是最像"能跑"的破坏：命中 root / 兄弟仍然对、未命中仍返回 NULL；只有"命中 child"与
  //   重复名的先序口径会红。⇒ 判据必须是**具体 EA**，不能只断言"能找到 root"。
  {
    file: 'apps/emulator-lift/src/runtime/d3dx9_mesh.cpp',
    from:
      '        if (!frameFindWalk(cpu, cpu.mem->rd32(node + kFrameFirstChildOff), depth + 1u, visited, name, out,\n' +
      '                           why))\n' +
      '            return false;\n' +
      '        if (*out != 0) return true;\n' +
      '        node = cpu.mem->rd32(node + kFrameSiblingOff);',
    to:
      '        node = cpu.mem->rd32(node + kFrameSiblingOff);  // 变异：丢掉 +0x4C 子树递归',
    guard: 'ctest:d3dx9/mesh-hierarchy',
    ctest: 'd3dx9/mesh-hierarchy',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-mesh',
    what:
      '把 `frameFind` 的子树递归丢掉（只扫兄弟链）⇒ `d3dx9/mesh-hierarchy · frame-find` 里 ' +
      '`Child` 命中红（期望 0x…0F0、实得 0），重复名 `Dup` 也落到 Sibling 而不是 Child；' +
      '命中 root/兄弟两条仍绿 ⇒ 只断言"找到了根"会假绿',
  },

  // ── 3D P2 · `D3DXComputeNormals` 的**归一化**（`src/runtime/d3dx9_mesh.cpp`；守卫 = `tests/d3dx9_mesh.cpp`）──
  //   故障形态：面法线累加照样做、NORMAL 照样写回、HRESULT 照样 S_OK，只是**不归一化**。
  //   这是最像"能跑"的破坏：平面四边形仍是 +Z 方向（长度 2），折面片共享顶点是 (0,-1,1) ——
  //   只断言"法线非 0 / 方向大致对"会假绿 ⇒ 判据必须是**逐 float 的单位向量**。
  {
    file: 'apps/emulator-lift/src/runtime/d3dx9_mesh.cpp',
    from: '            const float inv = 1.0f / std::sqrt(len2);',
    to: '            const float inv = 1.0f;  // 变异：不做归一化',
    guard: 'ctest:d3dx9/mesh-hierarchy',
    ctest: 'd3dx9/mesh-hierarchy',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-mesh',
    what:
      '`computeNormals` 不归一化（`1/sqrt(len2)` → 1）⇒ `d3dx9/mesh-hierarchy · normals` 的平面四边形顶点 ' +
      'NORMAL 变成 (0,0,2)、折面片共享顶点变成 (0,-1,1)，逐 float 期望红；加宽克隆 / 失败面那几条仍绿 ⇒ ' +
      '只断言"算出了非零法线"会假绿',
  },

  // ── GPU 路线 P2 ② · Fade 的 `1-Alpha` 写成 `Alpha`（`src/runtime/d3d9_gpu.cpp` 的 **MSL** 块）──
  //   故障形态：alpha 归一化的插值方向反了（`c0.a*(1-Alpha)` → `c0.a*Alpha`）。
  //   ★ `from` 特意带上前一行 `tex1.sample(...)`：DXBC 块里有**同样三行**算术（两份源必须逐句一致），
  //     不带上下文就会命中 DXBC 那份 ⇒ 在 mac 上（只编 MSL）**假绿**。

  // ── 墙钟 vs uptime（BUG-30）：`GetSystemTime` 退回"把 uptime 当 1970 epoch"的修前形状 ──
  //   ★ 代表"把两条读数又合成一条"这一类错：uptime 读数本身是单调的、`GetTickCount` 仍然对，
  //     所以**只有**"墙钟要真的是 epoch"那一半的断言会红（年份 / 月日逐位不符）。
  //   ⛔ 不选 `GetLocalTime` 的同一行：它还会经过时区，红了分不清是 uptime 混进来还是偏移错了。
  {
    file: 'apps/emulator-lift/src/shims/kernel32_time.cpp',
    from:
      '    writeSystemTime(cpu, call.u32(0), civilFrom100ns(cpu.clock->wall100ns()), "GetSystemTime");',
    to:
      '    writeSystemTime(cpu, call.u32(0), civilFrom100ns(cpu.clock->now100ns()), "GetSystemTime");  // 变异：退回 uptime',
    guard: 'ctest:kernel32-time',
    ctest: 'kernel32-time',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-kernel32-time',
    what:
      'GetSystemTime 退回 `now100ns()`（宿主 uptime）⇒ 注入的墙钟 2024-03-05T12:34:56.789Z 被展开成 ' +
      '1970-01-01 + 1 h ⇒ `kernel32-time` 的 wall-vs-uptime-split 在年份 / 月日 / 时分秒上红' +
      '（uptime 那一半仍绿，正是 BUG-30 的修前形状）',
  },

  // ── M0 · UI 画布原点（`REQ-01M7PEG94GXE2V10DZYCZ0B5SR`；守卫 = `tests/ui_canvas.cpp`）──
  //   ★ 代表"把 B2 的居中偏移丢掉"这一类静默错：16:9 时偏移本来就是 0，所以**只有**
  //     非 16:9 的两条断言会红（320×240 ⇒ (0,30)、1024×768 ⇒ (0,96)）。
  //     实现里把画布锚到画面左上角的那一刻，HUD 在 4:3 画面下会贴到黑边上沿 ——
  //     窗口像素测试也能看见，但这条纯函数是**最早**能红的一层（无 SDL / 无 GPU）。
  {
    file: 'apps/emulator-lift/src/ui/canvas.h',
    from: '    const int ox = (pic_w - cw) / 2;\n    const int oy = (pic_h - ch) / 2;',
    to: '    const int ox = 0;  // 变异：丢掉居中偏移\n    const int oy = 0;',
    guard: 'ctest:ui-canvas',
    ctest: 'ui-canvas',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-canvas',
    what:
      '`uiCanvasOrigin` 丢掉 `((pic−ref·s)/2)` 的居中偏移 ⇒ 非 16:9 的 320×240 / 1024×768 用例' +
      '期望 (0,30)/(0,96) 得 (0,0) ⇒ ui-canvas 当场红；★ 16:9 用例仍绿（这正是"只测 16:9 会假绿"）',
  },

  // ── AOT fault 现场（`REQ-01M7PG086DG4BBPA40VCVZTP4X` A；守卫 = `tests/fault_report.cpp`）──
  //   ★ 代表"现场只打一部分"这一类错（BUG-32 的原始症状就是 fault 只有 3 行）：把 32 字栈缩成
  //     4 字 ⇒ 第 32 个字不见了 ⇒ `fault-report` 的 `A000001F` 断言当场红。寄存器 / eip / 块 EA
  //     的断言在同一个用例里，它们各自也能单独红。

  // ── UI 脚本沙箱（A；守卫 = `tests/ui_script_quickjs.cpp` 的 sandbox 用例）──
  //   ★ 代表"漏掉 `Function.prototype.constructor` 的清除"这一类**静默沙箱洞**：只删
  //     `globalThis.Function` 时，脚本仍可 `(function(){}).constructor('return 1')()` 重新编译源码
  //     （0.10.1 实测）—— 界面照常画、没有崩溃、没有任何症状。
  //   ★ 为什么选这一条：它是"删一家不够"的唯一一处；其它几项（eval / Function / Math.random）
  //     各自删掉都会让 sandbox 用例的不同断言红，但只有这一条会把"能编译"重新打开。
  //   ★ 判据不变的红/绿：不删时 `(function(){}).constructor === Function` ⇒ 测试里那句
  //     `('return 1')()` 成功返回 1 ⇒ 记到的值不是 TypeError ⇒ 用例退出码非 0。
  {
    file: 'apps/emulator-lift/src/ui/script_quickjs.cpp',
    from: '        if (!deleteProperty(ctx, function_proto.raw(), "constructor", err)) ok = false;',
    to: '        // 变异：不清 Function.prototype.constructor（沙箱洞：.constructor 仍是 Function）',
    guard: 'ctest:ui-script-quickjs',
    ctest: 'ui-script-quickjs',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-script-quickjs',
    what:
      '沙箱漏清 `Function.prototype.constructor` ⇒ `(function(){}).constructor` 仍是 Function 构造器 ⇒ ' +
      '脚本用 `("return 1")()` 重新编译源码（ui-script-quickjs 的 fn-ctor / global-ctor 断言不是 TypeError）⇒ 红',
  },

  // ── 默认 HUD 脚本（B；守卫 = `tests/ui_hud_script.cpp` 的逐行文案 + 版式断言）──
  //   ★ 代表"HUD 版式漂了"这一类**静默**错误：窗口照开、底色照画、一条都不报，只是面板不再
  //     贴左 / 不再垂直居中（D4 的父级裁决；`(0,360)` 的像素判据也会跟着红）。
  //   ★ 脚本是**运行时读**的外置文件（`scripts/ui/hud.js`）⇒ 变异不需要重编产品；但 mutation
  //     仍会建该 CTest 的可执行 target（`buildTarget`），这是可接受的代价。
  //   ★ 为什么是这一行：`y = round((720 - panelH) / 2)` 是 D4 版式的**唯一**算术（每帧按行数重算）；
  //     改成 0 ⇒ `ui-hud-script` 的 `2*y+panelH ∈ {720,721}` 立刻落空（`frame` 行那条旧锚已作废）。
  {
    file: 'apps/emulator-lift/scripts/ui/hud.js',
    from: '  const panelY = Math.round((720 - panelH) / 2);\n',
    to: '  const panelY = 0;  // 变异：面板不再垂直居中（回到左上角）\n',
    guard: 'ctest:ui-hud-script',
    ctest: 'ui-hud-script',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-hud-script',
    what: 'HUD 面板不再垂直居中（`y` 恒 0）⇒ 面板回到左上角（ui-hud-script 的居中几何断言落空）⇒ 红',
  },

  // ── 帧列表 / 栈顶脚本名（E；守卫 = `tests/ui_frames.cpp` 的 top / 顺序断言）──
  //   ★ 代表"栈顶定义漂成别的判据"这一类**静默**错误：列表照出、名字照解析、HUD 照画，
  //     只是 `top` 再也不是 `slot == cur`（例如"最高活动槽" / 恒 false）—— 玩家看到的脚本名
  //     会在槽乱序装载时变成另一格，而没有任何报错。
  //   ★ 为什么是这一行：`top` 是**唯一**把 `cur` 与列表连起来的判据；`engine_frames.cpp` 的
  //     其它行（活动判据 / 排序 / err 分支）各有独立断言，但只有这一行是"产品口径"本身
  //     （报告 U5：`top = cur` 是用户裁决，不是引擎事实）。改成恒 false 后
  //     `ui-frames` 的 `active-slots-and-names` 立刻在 `expectList` 的 top 列落空。
  {
    file: 'apps/emulator-lift/src/runtime/engine_frames.cpp',
    from: '        info.top = (slot == cur);',
    to: '        info.top = false;  // 变异：栈顶判据失效（列表照给，top 恒 false）',
    guard: 'ctest:ui-frames',
    ctest: 'ui-frames',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-frames',
    what:
      '`top = (slot == cur)` 改成 `top = false` ⇒ 没有任何一项是栈顶（ui-frames 的 top 列断言落空）⇒ 红',
  },

  // ── 宿主桥的结果对象（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 3；守卫 = `tests/ui_script_quickjs.cpp`）──
  //   ★ 代表"结束的结果没回到脚本"这一类**静默**错误：窗口关了、剪贴板也写了，但脚本拿到
  //     `undefined` ⇒ HUD 的状态行整行不出现（或一按就把叠层打死）—— 屏幕照画，没有任何日志。
  //   ★ 为什么落在这一行：`profileEnd` 的**唯一**返回值就是这里；`makeProfileEndResult` 仍被调用
  //     （只是把结果丢掉）⇒ 没有额外的编译告警会"帮忙"让守卫红 —— 红点只能是 `host-bridge` 的
  //     返回形状断言（`e.ok` on `undefined` ⇒ TypeError ⇒ render false）。

  // ── 帧列表的 `pos_ok`（切片 3；守卫 = `tests/ui_frames.cpp`）──
  //   ★ 代表"pos 读数没真的进表"这一类**静默**错误：帧列表照给、名字照解析、`top` 照对，
  //     只是 top 项永远没有 `pos`（HUD / 未来 `game.when` 看不到执行点）—— 没有任何报错。
  //   ★ 为什么落在这一行：`readScriptPositionAt` 的结果**只有这里**写进 `UiFrameInfo`；
  //     改成恒 false 之后 `ui-frames` 的 `pos-formula` / `pos-only-top` 当场红。
  {
    file: 'apps/emulator-lift/src/runtime/engine_frames.cpp',
    from: '            info.pos_ok = p.valid;',
    to: '            info.pos_ok = false;  // 变异：帧列表不再暴露位置',
    guard: 'ctest:ui-frames',
    ctest: 'ui-frames',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-frames',
    what:
      'ui-frames-pos-ok：`info.pos_ok` 恒 false（帧列表不再暴露位置）⇒ ' +
      'ui-frames 的 pos-formula / pos-only-top 当场红（top 项应有 `0x3C + (pc − base)`）',
  },

  // ── 栅格化的宿主级 OOM 上界（P1；守卫 = `tests/ui_text.cpp` 的 `ui-text/huge-rect-rejected`）──
  //   ★ 代表"UI 脚本（hud 回退 / 插件 render）给一个超大 w/h 就能触发**宿主级**超大分配"这一类**用户可触发**的错误：
  //     没有上界时 `ui.rect({w:2e9,h:2e9})` 抛 std::length_error（异常穿到 presenter ⇒ latch、
  //     停止提交），`1e6×1e6`（4 TB）则直接被系统 SIGKILL。这不是"画不出来"，是**宿主进程**的风险。
  //   ★ 为什么是这条常量：`rasterize` 分配前有**两道**门 —— 单边 8192 与总字节 64 MiB。
  //     面积型（1e6×1e6）会被第二道兜住 ⇒ 只放宽单边时它仍是 false（变异假绿）。
  //     所以用例另有一条 **1e6×1**（4 MB，面积远小于 64 MiB）的 witness：单边上限一旦放宽，
  //     它就真的栅格化成功 ⇒ `!rasterized` 落空。变异跑起来也**不会**去申请 4 TB
  //     （① 仍被 64 MiB 门拦住，② 只申请 4 MB）。
  {
    file: 'apps/emulator-lift/src/ui/raster.cpp',
    from: 'constexpr int kMaxRasterDim = 8192;',
    to: 'constexpr int kMaxRasterDim = 1 << 20;  // 变异：单边上限放宽 128 倍（面积上限仍在）',
    guard: 'ctest:ui-text',
    ctest: 'ui-text',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-text',
    what: '单边上限 8192 放宽到 1<<20 ⇒ 1e6×1（4 MB）的 rect 被接受并栅格化 ⇒ huge-rect-rejected 的 `!rasterized` 落空 ⇒ 红',
  },

  // ── `--scale` 的**调用点**（守卫 = `tests/present_window.cpp` 的
  //    `present-window/scale-window-follows-frame`）──
  //   ★ 代表"有公式、但呈现汇点不乘 scale"这一类**静默**失效（2026-11-19 的现场）：
  //     `--scale` 只在 `SDL_CreateWindow` 生效；第一帧 Present 时 `SDL_SetWindowSize` 把窗口
  //     设回 guest 后缓冲尺寸（1280×720）⇒ 缩放被抹掉，无报错、无 readout 变化。
  //   ★ 为什么变异落在**调用点**而不是 `windowSizeForFrame`：纯公式测试（`tests/window_scale.cpp`）
  //     测得到公式、测不到"调用点不调用它"—— 而那正是这次的失效形态。
  //   ★ 为什么只改 SDL_Renderer 那一路：`present-window`（dummy + software）走的就是它；
  //     把乘子换成 1.0 ⇒ 期望 1920×1080 实得 1280×720（第二条 960×720 ⇒ 640×480 同时红）。
  {
    file: 'apps/emulator-lift/src/runtime/present_sdl.cpp',
    from: '            const WindowSize want = windowSizeForFrame(w, h, impl_->scale_report.scale);',
    to: '            const WindowSize want = windowSizeForFrame(w, h, kDefaultScale);  // 变异：丢掉 scale 乘子',
    guard: 'ctest:present-window',
    ctest: 'present-window',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-present-window',
    what:
      '呈现汇点把窗口尺寸设回**帧尺寸**（丢掉 `--scale` 乘子）⇒ 第一帧 Present 之后窗口 1280×720 ' +
      '而不是 1920×1080（scale-window-follows-frame 的 ww/wh 与 960×720 四条断言红）',
  },

  // ── 关窗看门狗**已删除**（2026-12-04 裁决：宿主只投递 `WM_CLOSE`，停不停由 guest 决定；
  //    见 `docs/03-emulator/host-pump.md` §6）──
  //   ★ 守卫 = `tests/present_window.cpp` 的 `present-window/close-no-stop-after-30-frames`
  //     与 `close-posts-wm-close-no-stop`：变异把**按帧**看门狗加回 `submitFrame` 开头。
  //   ★ 为什么是这个形态：这正是被裁决删除的**原缺陷**（"投 `WM_CLOSE` 后 3 帧就停"），
  //     ⛔ 不是人造破坏；按**帧**而不是按墙钟，是因为 `present-window` 走 dummy/software，
  //     帧是唯一确定的时钟（墙钟倒计时在测试里本来就不可判定）。
  {
    file: 'apps/emulator-lift/src/runtime/present_sdl.cpp',
    from:
      'bool SdlWindow::submitFrame(const SurfaceArena& arena, const GuestSurface& surface, std::string* err) {\n' +
      '    if (impl_->device_lost) {',
    to:
      'bool SdlWindow::submitFrame(const SurfaceArena& arena, const GuestSurface& surface, std::string* err) {\n' +
      '    // [变异] 按帧加回关窗看门狗：guest 3 帧还没走完关窗链 ⇒ 宿主抢停（原缺陷形态）\n' +
      '    static int close_frames_left = 3;\n' +
      '    if (!impl_->close_pending) {\n' +
      '        close_frames_left = 3;\n' +
      '    } else if (--close_frames_left == 0) {\n' +
      '        impl_->requestStop("grace-expired");\n' +
      '    }\n' +
      '    if (impl_->device_lost) {',
    guard: 'ctest:present-window',
    ctest: 'present-window',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-present-window',
    what:
      '关窗看门狗按帧加回（3 帧后 `requestStop("grace-expired")`）⇒ 宿主抢在 guest 之前收 run ⇒ ' +
      '`close-no-stop-after-30-frames` 的"30 帧内每帧 !stopRequested()"与 `close-posts-wm-close-no-stop` 当场红',
  },

  // ── 窗口报告文本化（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 1；守卫 = `tests/window_prof.cpp`）──
  //   ★ 代表"抽函数时漏掉一段"这一类静默失效：`endWindow()` 的文本现在只有一份实现
  //     （`formatWindowReportText`），少打一行 ⇒ 金样逐字节断言 + 段落闭合断言同时点名。
  //   ★ 为什么落在 `window_prof.cpp`：文本的唯一实现在那里（头文件里改会重编整条 AOT 臂）。
  {
    file: 'apps/emulator-lift/src/aot/window_prof.cpp',
    from: '    out += formatLine("instrument  : %10.3f ms  %5.1f%%  （%.1f ns/取时 × %llu 次）\\n",\n                      ms(t.instrument), pct(t.instrument), w.clock_read_ns,\n                      static_cast<unsigned long long>(w.sampled * 3 + w.shim_calls * 2));',
    to: '    // 变异：删掉 instrument 行（报告少一段）',
    guard: 'ctest:aot-window-report-text',
    ctest: 'aot-window-report-text',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-window-report',
    what:
      '删掉 `instrument` 行 ⇒ 报告文本少一段 ⇒ `aot-window-report-text` 的金样逐字节断言与' +
      '段落闭合断言当场红（stdout 逐字不变的证据失效）',
  },

  // ── `emulator-lift-gen` 的输出字节恒为 ASCII（F；守卫 = `tests/lift_gen_ascii_output.cpp`）──
  //   ★ 代表"构建期工具吐非 ASCII ⇒ ninja 捕获回放 / 管道 / 重定向消费者按本地码页解码 = 乱码"
  //     这一类**静默**缺陷：构建成功、退出码 0，只有日志不可读。
  //   ★ 为什么改 usage 首行：它在 `--help` 的**第一条**输出里（守卫的 ① 路径必然打到），且
  //     改回中文是**原缺陷的形态**（不是人造破坏）；`--help` 不需要任何资产 ⇒ 变异跑得起。
  //   ★ `buildTarget` 指**测试 target**（`ctestCommandTarget` 的唯一权威），而它
  //     `add_dependencies(... emulator-lift-gen)` ⇒ 产品 exe 会一起重建（否则变异落在产品 TU 里、
  //     守卫跑变异前的二进制 = 假绿；静态检查 `checkSpawnDependencies` 也钉着这一行）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen.cpp',
    from: '        "emulator-lift-gen - Shape A / T1a: entry EA set + PE bytes -> LLVM IR (`.ll`)\\n"',
    to: '        "emulator-lift-gen —— Shape A / T1a：入口 EA 集合 + PE 字节 → LLVM IR（`.ll`）\\n"',
    guard: 'ctest:gen-ascii-output',
    ctest: 'gen-ascii-output',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gen-ascii-output',
    what:
      '把 usage 首行改回中文（原缺陷形态）⇒ `--help` 的 stdout 出现非 ASCII 字节 ⇒ ' +
      'gen-ascii-output 的"每个字节 < 0x80"断言当场红',
  },

  // ── DirectShow：`JoinFilterGraph` 的**成员槽**（守卫 = `tests/dshow_graph.cpp` 的
  //    `dshow-join-filter-graph`）──
  //   ★ 代表"看错字段"这一类**静默**失效（2026-11-19 的现场）：`[filter+0x34]` 是 m_pGraph
  //     （唯一写点 `0x4D02ED mov [edi+34h],eax`），`[filter+0x6C]` 是渲染器缓存的**输入 pin**
  //     （`GetPin` 懒建，`0x4D5B3C`）—— 在 AddFilter 里检查后者必然为 0 ⇒ 每次播片报一条假 Error。
  //   ★ 为什么改回 `0x6C` 能红（且不是恒真）：join 真的把 graph 写进了 `+0x34`，产品却去读
  //     `+0x6C`（那时 pin 还没建）⇒ 判定"join 没落盘" ⇒ 那条 Error 回来 ⇒
  //     `dshow-join-filter-graph` 的 `!hasErrorLine(log, "JoinFilterGraph")` 落空。
  {
    file: 'apps/emulator-lift/src/runtime/dshow/graph.cpp',
    from: 'constexpr std::uint32_t kFilterGraphField = 0x34; // m_pGraph（EA 锚 0x4D02ED）',
    to: 'constexpr std::uint32_t kFilterGraphField = 0x6C; // 变异：看错槽（那是 GetPin 缓存的输入 pin）',
    guard: 'ctest:dshow-graph',
    ctest: 'dshow-graph',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-dshow-graph',
    what:
      '`kFilterGraphField` 0x34→0x6C（把 m_pGraph 看成渲染器的输入 pin）⇒ join 已落盘的 +0x34 读不到、' +
      'AddFilter 之后每条 JoinFilterGraph 都误报"没落盘" ⇒ dshow-join-filter-graph 红',
  },

  // ── CMake 打印面：把一条 `message()` 改回中文（守卫 = `tools/test/cmake-print-ascii.test.mjs`）──
  //   ★ 这是"936 乱码"那一类缺陷的**原缺陷形态**（2026-11-19 现场：`build.ninja` 的 `DESC =` 直出 UTF-8）。
  //   ★ ⛔ **不需要 `buildTarget` / `buildDir`**：该守卫是 pure `.mjs`（只读仓库内文本），
  //     变异走 `node --test <file>`、不编 C++、不跑 ctest ⇒ 按 CTest 条目的形状填 `buildTarget` 反而会让
  //     `staticManifestCheck` 去找一个不存在的 `add_test`（那是给 CTest 条目用的映射）。
  {
    file: 'apps/emulator-lift/CMakeLists.txt',
    from: '        message(STATUS "input inventory: present  ${_lift_abs}")',
    to: '        message(STATUS "输入盘点：present  ${_lift_abs}")',
    guard: 'tools/test/cmake-print-ascii.test.mjs',
    what:
      '把 configure 期的 `input inventory: present` 那条 `message()` 改回中文（原缺陷形态）⇒ ' +
      'CMake 会打印的引号实参里又出现 UTF-8 ⇒ cmake-print-ascii 的"每字节 < 0x80"断言当场红',
  },

  // ── `D3DPRESENT_PARAMETERS.PresentationInterval` 的白名单（G；守卫 = `tests/present_interval.cpp`）──
  //   ★ 代表"读了不消费 ⇒ 静默按 IMMEDIATE 放行"这一类**静默**背离（2026-11-19 的现场）：
  //     guest 把配置改成 `display:PresentInterval=1/2` 时真机会被 vblank 挡住，我们会跑得更快，
  //     而**没有任何症状**（日志 / 像素 / 帧数都不会变）。裁决 = 白名单 + 响亮停，不做近似。
  //   ★ 为什么变异落在**判定函数体**而不是调用点：调用点只有一处（`readPresentParams`），
  //     判定一旦恒真，那个调用点就退化成"白读一个字段" —— 这正是修前的形态。
  //   ★ `(void)interval` 不是摆设：本工程是 `/W4 /WX`，删掉形参引用会炸成"未使用形参"
  //     ⇒ 变异变成**构建失败**，在自检里记"不可判定"而不是"守卫红了"。
  {
    file: 'apps/emulator-lift/src/runtime/d3d9.cpp',
    from: '    return interval == kPresentIntervalImmediate;',
    to: '    (void)interval;\n    return true;  // 变异：白名单恒接受（修前形态：读了不消费）',
    guard: 'ctest:present-interval',
    ctest: 'present-interval',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-present-interval',
    what:
      '把白名单判定改成恒 `true` ⇒ DEFAULT(0) / ONE(1) / TWO(2) / FOUR(4) / EIGHT(8) 全被接受 ⇒ ' +
      'present-interval 的 10 条 `!presentIntervalSupported(v)` 断言当场红',
  },

  // ── typed global：int 槽写成**明文**（守卫 = `tests/control_globals.cpp`）──
  //   ★ 代表"写了但没生效"这一类**静默**缺陷：引擎读到的是它 DEC 后的垃圾位模式 —— 工具回 ok:true、
  //     脚本里那个 global 却没有任何变化，而日志 / 截图都不会喊。analysis §2.4 / §3.3(d) 第 6 条。
  //   ★ 为什么落在**写**而不是读：读错只影响诊断；写错会**改坏 guest 状态**，而且看起来成功了。
  {
    file: 'apps/emulator-lift/src/runtime/script_globals.cpp',
    from: '    mem.wr32(slot.addr, encodeInt(value.u32, key));  // ★ ENC，⛔ 不是明文',
    to: '    mem.wr32(slot.addr, value.u32);  // 变异：写明文（引擎 DEC 出垃圾 ⇒ "写了但没生效"）',
    guard: 'ctest:lift-control-globals',
    ctest: 'lift-control-globals',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-control-globals',
    what:
      'script-globals-int-enc-plaintext：把 int/uint 的写入从 `ENC(value, key)` 换成**明文** ⇒ ' +
      'lift-control-globals 的 "槽里必须是 ENC / 读回原值"断言当场红（NaN 与 float 不受影响 ⇒ 红点必须点名 int 往返）',
  },

  // ── typed global：十六进制口径退回"自动识别十进制"（守卫 = `tests/control_globals.cpp`）──
  //   ★ 父级 2026-11-19 追加裁决：index / int-uint value **只收带 0x 前缀的十六进制**，纯十进制一律拒。
  //   ★ 为什么这是判据而不是风格：`b1b6` 是 hex raw，支持十进制就会把 `45494` 与 `0xb1b6` 当成两个
  //     都可能的意思（"0xB1B6 到底是 hex 还是十进制"的歧义回来）—— 静默写错槽比报错更糟。
  {
    file: 'apps/emulator-lift/src/runtime/control_ws.cpp',
    from: "    if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return false;",
    to:
      '    // 变异：退回到"自动识别十进制"（父级 2026-11-19 已裁决只收 0x 前缀）\n' +
      "    if (!(text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))) {\n" +
      '        try {\n' +
      '            std::size_t used = 0;\n' +
      '            const unsigned long v = std::stoul(text, &used, 10);\n' +
      '            if (used != text.size() || v > 0xFFFFFFFFul) return false;\n' +
      '            *out = static_cast<std::uint32_t>(v);\n' +
      '            return true;\n' +
      '        } catch (...) {\n' +
      '            return false;\n' +
      '        }\n' +
      '    }',
    guard: 'ctest:lift-control-globals',
    ctest: 'lift-control-globals',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-control-globals',
    what:
      'control-global-hex-only：把 `parseHex32Text` 的"只认 0x 前缀"改成"0x 或十进制都吃" ⇒ ' +
      'lift-control-globals 的 `parseGlobalIndexLiteral("45494") == type_mismatch` 断言当场红（十进制 index 被静默接受）',
  },

  // ── UI 脚本 ES module 的 rejection 面（切片 2 前半；守卫 = `tests/ui_script_modules.cpp`）──
  //   ★ 代表"module 求值返回的 Promise 没人查 rejection"这一类**静默**失效：脚本明明在顶层抛了，
  //     overlay 只是"不画"（load 走到入口检查才报一句没有 render），没有任何人看见真正的异常。
  //   ★ 为什么落在这一行：drain / rejection 检查是本单**唯一**把 module 异常带回宿主 err 的地方；
  //     `JS_Eval(MODULE)` 的失败在正常路径上是 rejected Promise 而不是 JS_EXCEPTION。
  //   ★ 判据不变的红/绿：改成恒 false 后 `thrower.js` 的 `module-boom` 不会出现在 err 里
  //     （改为入口缺失的错误）⇒ `module-throw-surfaced` 的 err 子串断言落空。
  {
    file: 'apps/emulator-lift/src/ui/script_quickjs.cpp',
    from: '            if (state == JS_PROMISE_REJECTED) {',
    to: '            if (false && state == JS_PROMISE_REJECTED) {  // 变异：静默吞掉 module 的 rejection',
    guard: 'ctest:ui-script-modules',
    ctest: 'ui-script-modules',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-script-modules',
    what:
      'module 求值返回的 Promise 的 rejection 检查改成恒 false ⇒ module 顶层的异常被静默吞掉 ⇒ ' +
      'ui-script-modules 的 module-throw-surfaced 在 err 里看不到 `module-boom` ⇒ 红',
  },

  // ── 注入闸门（2026-11-19 裁决；守卫 = `tests/input_inject_visible.cpp`）──
  //   ★ 代表"按下没被按键电平读到就抬起"这一类**静默**失效：`inputSampleCount()` 把 `GetCursorPos`
  //     也算样本 ⇒ 位置读点满足闸门、`GetAsyncKeyState` 一次都没读过按下（现场读数
  //     `reason=forced samples==press_samples`）。这正是本轮要修掉的根因。
  //   ★ **2026-11-27**（`REQ-01M875NDRETPPNN68VCE3VMCT1`）：`InputPlan` 驱动的那几条子用例已删；
  //     今天本条由**插件路径**的 `inject/executor-click-crosses-callback` 抓住（实测：改回总样本数
  //     ⇒ 同一个回调里就抬起 ⇒ 该用例的"同回调凑满闸门① 仍不许抬"当场红；CTest 退出码 8）。
  {
    // ★ C1a（2026-11-19）：闸门①的实现从旧 `InputPlan` 的实现文件（`input_plan.cpp`，
    //   2026-11-27 已随入口删除）搬进了 `PointerCore::releaseDue`（`runtime/pointer_core.cpp`），
    //   读数改走 `PointerPoint::key_level_reads` ⇒ 本条 `file`/`from` 跟着指到新落点
    //   （机制点名与 `what` 不变）。
    file: 'apps/emulator-lift/src/runtime/pointer_core.cpp',
    from: '        const bool key_seen = pt.key_level_reads >=\n' +
          '                              r.press_key_reads + kKeyLevelReadsBeforeRelease;',
    to: '        const bool key_seen = wm.inputSampleCount() > r.press_samples + 1;  // 变异：闸门退回"总样本数"',
    guard: 'ctest:input-inject-visible',
    ctest: 'input-inject-visible',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-input-inject-visible',
    what:
      '抬起闸门从"按下之后至少 N 个 **KeyLevel** 读点"退回"总样本数前进两拍"（`inputSampleCount`，' +
      '它把 `GetCursorPos` 也算样本）⇒ 同一个回调里凑满两拍样本就抬起 ⇒ input-inject-visible 的 ' +
      '`inject/executor-click-crosses-callback`（插件路径：同回调凑满闸门① / 过墙钟兜底都不许抬）当场红',
  },

  // ── 注入闸门 ②'：抬起必须**跨过一个完整 guest 回调**（2026-11-21；守卫 = `tests/input_inject_visible.cpp`）──
  //   ★ 代表"按下与抬起落在同一个 guest 回调里"这一类**静默**失效：闸门① 的 2 个 KeyLevel 读点
  //     可以全在同一个回调里满足（实测失败臂 press→release 只跨 6 个读点、frames 244→244），
  //     回调体的状态机一次也没看到按下电平 ⇒ 单发 `click … right` 4/5 成。
  //   ★ 判据不变的红/绿：把 `callback_ok` 改成恒 true ⇒ `inject/executor-click-crosses-callback`
  //     在"同一个回调里凑满闸门① / 墙钟过兜底仍不许抬起"那一拍当场红（旧 `InputPlan` 驱动的那条
  //     同名正例已随类一起删除，2026-11-27）。
  {
    file: 'apps/emulator-lift/src/runtime/pointer_core.cpp',
    from: '        const bool callback_ok = !pt.callback_boundary ||\n' +
          '                                 (pt.frames >= r.press_frames + kCallbackFramesBeforeRelease);',
    to: '        const bool callback_ok = true;  // 变异：抬起不再要求跨过 guest 回调',
    guard: 'ctest:input-inject-visible',
    ctest: 'input-inject-visible',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-input-inject-visible',
    what:
      '抬起不再要求跨过 guest 回调（`callback_ok` 恒 true）⇒ input-inject-visible 的 ' +
      '`inject/executor-click-crosses-callback`（同一回调里凑满闸门① + 墙钟过兜底仍不许抬起 / ' +
      '帧 N+1 仍不许抬起）当场红',
  },

  // ── UI 命中顺序（切片 2 后半；守卫 = `tests/ui_hit.cpp`）──
  //   ★ 代表"点到被压住的那个按钮"这一类**静默**错误：画面照画、两个按钮都在、点击也不报错，
  //     只是命中了**先画**的那一个（HUD 里后画的面板 / 按钮压在先画的上面，视觉与行为不一致）。
  //   ★ 为什么落在这一行：`hitTest` 的**唯一**语义就是"从绘制序末尾往前找"（后画的先命中）；
  //     改成正向遍历之后，`ui-hit/order-and-bounds` 的 `hitTest(7,7)` 会从 `b` 变成 `a`。
  {
    file: 'apps/emulator-lift/src/ui/hit.cpp',
    from: '    for (auto it = regions.rbegin(); it != regions.rend(); ++it) {',
    to: '    for (auto it = regions.begin(); it != regions.end(); ++it) {  // 变异：命中改正序（先画的先命中）',
    guard: 'ctest:ui-hit',
    ctest: 'ui-hit',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-hit',
    what:
      'ui-hit-order-reversed：`hitTest` 从**逆序**（后画的先命中）改成**正序** ⇒ 重叠区里点到被压住的 ' +
      '按钮 ⇒ ui-hit 的 order-and-bounds 在 `hitTest(7,7)` 上红（期望 `b`，得到 `a`）',
  },

  // ── UI 捕获路由：捕获中的 up 必须无条件吞掉（守卫 = `tests/ui_click_router.cpp`）──
  //   ★ 代表"guest 收到一个没有 down 的 up"这一类**静默**错误：HUD 吞了 down、把 up 放了过去，
  //     guest 的按钮电平 / 拖拽状态就卡在半截（而且没有任何报错）。
  //   ★ 为什么落在这一行：`handlePointer` 的 Up 分支里 `swallow = true` 是唯一让"捕获中的 up
  //     不进 guest"的地方；改成 false 之后，ui-click-router 的"捕获中的 up 必须吞掉"当场红。
  {
    file: 'apps/emulator-lift/src/ui/hit.cpp',
    from:
      '    if (!up_owed_) return decision;\n' +
      '    decision.swallow = true;\n' +
      '    up_owed_ = false;',
    to:
      '    if (!up_owed_) return decision;\n' +
      '    decision.swallow = false;  // 变异：捕获中的 up 未吞（guest 收到没有 down 的 up）\n' +
      '    up_owed_ = false;',
    guard: 'ctest:ui-click-router',
    ctest: 'ui-click-router',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-click-router',
    what:
      'ui-click-up-not-swallowed：捕获中的左键 up 从"无条件吞掉"改成"放行给 guest" ⇒ ' +
      'ui-click-router 的 `捕获中的 up 必须吞掉` 断言当场红（guest 的 down/up 不对称）',
  },

  // ── UI 一次性 click：消费之后必须清掉（守卫 = `tests/ui_click_router.cpp`）──
  //   ★ 代表"同一次点击被重复消费"这一类**静默**错误：按钮的回调每帧都跑一次（PROFILE 会被
  //     连续开 / 关好几轮），而屏幕上什么都不报。
  //   ★ 为什么落在这一行：`takeClick` 是"一次性"的唯一落点（宿主每帧 render 前取走一次）；
  //     不清 pending 之后，ui-click-router 的"click 只能被消费一次"立刻红。
  {
    file: 'apps/emulator-lift/src/ui/hit.cpp',
    from: '    if (out != nullptr) *out = std::move(*pending_);\n    pending_.reset();',
    to:
      '    if (out != nullptr) *out = std::move(*pending_);\n' +
      '    // 变异：消费后不清 ⇒ 下一次 render 还看得到同一个 click',
    guard: 'ctest:ui-click-router',
    ctest: 'ui-click-router',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-click-router',
    what:
      'ui-click-not-cleared：`ClickRouter::takeClick` 消费后不清 pending ⇒ 同一次点击被每次 render 重复消费 ⇒ ' +
      'ui-click-router 的 `click 只能被消费一次` 当场红',
  },

  // ── kit.js 的 hover 高亮分支（守卫 = `tests/ui_kit_script.cpp`）──
  //   ★ 代表"悬停没有任何视觉反馈"这一类**静默**错误：按钮照画、点击照常，只是没有高亮 ——
  //     用户以为鼠标没对上，而且没有任何日志 / 断言会喊。
  //   ★ 为什么落在这一行：三态里只有 `hovered` 这一条分支决定 hover 配色（active / disabled 各有
  //     自己的分支）；改成恒 idle 之后，ui-kit-script 的 `state=hover` 与"三态填充色互不相同"同时红。
  //   ★ JS 是**运行时读**的发行件 ⇒ 变异不需要重编产品；`buildTarget` 仍会建该 CTest 的可执行 target。
  {
    file: 'apps/emulator-lift/scripts/ui/kit.js',
    from: "  const state = disabled ? 'disabled' : (held ? 'active' : (hovered ? 'hover' : 'idle'));",
    to:
      "  const state = disabled ? 'disabled' : (held ? 'active' : (false ? 'hover' : 'idle'));" +
      '  // 变异：hover 高亮分支失效',
    guard: 'ctest:ui-kit-script',
    ctest: 'ui-kit-script',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-kit-script',
    what:
      'ui-kit-hover-branch：把 Button 的 hover 分支改成恒 idle ⇒ 悬停不再高亮 ⇒ ' +
      'ui-kit-script 的 `state=hover` 断言与"三态填充色互不相同"当场红',
  },

  // ── D3DXSprite 的混合因子必须来自设备状态（`REQ-01M7R1ABAP86QVMNBZ5S4EDKD5`；
  //    守卫 = `tests/d3dx9_sprite_blend.cpp`）──
  //   ★ 代表"引擎的加性混合被静默当成别的混合"这一类**静默**错误：画面照出，只是那颗 sprite 的
  //     （几乎全黑的）背景被不透明地盖成黑块（SAVE05 的 120×120 黑框），没有任何日志 / 断言会喊。
  //   ★ 为什么落在这一行：`spriteBlendState` 是 sprite 路**唯一**把设备状态映射到
  //     `GpuRasterState` 的地方；忽略 rs ⇒ 又回到写死的 `SrcAlpha / InvSrcAlpha`（本单的缺陷本体）。
  //   ★ 措辞纪律：这件事**与影片没有关系**（同帧 dshow 影片只是相关读数，未直读）。
  //   ★ 判据不弱化：纯 ① 的 `dst_blend == One` 与接线 ① 的 `got.dst_blend == One` 直接红；
  //     附加红点 = 表达不了的因子从"false + why"退化成"静默成功"（wiring ④ 会看到它入队）。
  {
    file: 'apps/emulator-lift/src/runtime/d3dx9_sprite.cpp',
    from:
      'bool spriteBlendState(const d3d9::BlendStateSnapshot& rs, bool alpha_blend_flag, GpuRasterState* out,\n' +
      '                      std::string* why) {\n' +
      '    return d3d9::gpuBlendStateFor(rs.src_color, rs.dst_color, rs.color_op, rs.separate_alpha, rs.src_alpha,\n' +
      '                                  rs.dst_alpha, rs.alpha_op, alpha_blend_flag, out, why);\n' +
      '}',
    to:
      'bool spriteBlendState(const d3d9::BlendStateSnapshot&, bool alpha_blend_flag, GpuRasterState* out,\n' +
      '                      std::string*) {\n' +
      '    // 变异：忽略设备状态，退回写死的 SrcAlpha / InvSrcAlpha\n' +
      '    if (out == nullptr) return false;\n' +
      '    out->blend = alpha_blend_flag;\n' +
      '    out->separate_alpha_blend = alpha_blend_flag;\n' +
      '    out->src_blend = GpuBlendFactor::SrcAlpha;\n' +
      '    out->dst_blend = GpuBlendFactor::InvSrcAlpha;\n' +
      '    out->blend_op = GpuBlendOp::Add;\n' +
      '    out->src_blend_alpha = GpuBlendFactor::SrcAlpha;\n' +
      '    out->dst_blend_alpha = GpuBlendFactor::InvSrcAlpha;\n' +
      '    out->blend_op_alpha = GpuBlendOp::Add;\n' +
      '    return true;\n' +
      '}',
    guard: 'ctest:d3dx9-sprite-blend',
    ctest: 'd3dx9-sprite-blend',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-sprite-blend',
    what:
      'sprite-blend-state-ignored：`spriteBlendState` 忽略设备状态、退回写死的 `SrcAlpha/InvSrcAlpha` ⇒ ' +
      'd3dx9-sprite-blend 的纯 ① `dst_blend == One` 与接线 ① `got.dst_blend == One` 当场红；' +
      '表达不了的因子也从 false+why 退化成静默成功（接线 ④ 的"不入队 + skipped 涨"红）',
  },

  // ── D3DXSprite 的 `Begin(ALPHABLEND)` 必须像真 D3DX 那样设/恢复 27/19/20
  //    （`REQ-01M7R3YPQPNPBZ327H89Q8RTEE`；守卫 = `tests/d3dx9_sprite_blend.cpp`）──
  //   ★ 代表"普通 sprite 批次读到引擎残留的 ONE/ZERO ⇒ 透明黑 texel 写进后缓冲"这一类**静默**错误：
  //     画面照出，只是走廊石地 / 对话框底板全黑（对话框黑度 1.23% → 33.70%），没有任何日志会喊。
  //   ★ 为什么落在这一行：`Begin` 里那三句 `writeRenderState` 是"D3DX 自己先设好默认因子"的
  //     唯一落点；禁掉它 ⇒ 合成路读到 Begin 之前的 2/1（引擎从没替 sprite 设过 5/6）。
  //   ★ 判据不弱化：`begin-restores-blend-state` 的 `19==5` / `20==6` 与 `pixel-transparent-texel`
  //     的"透明 texel 不改背景"直接红。
  {
    file: 'apps/emulator-lift/src/runtime/d3dx9_sprite.cpp',
    from:
      '                for (int i = 0; i < 3; ++i) {\n' +
      '                    std::string write_why;\n' +
      '                    if (!d3d9::writeRenderState(cpu, dev.state, ids[i], values[i], &write_why)) {',
    to:
      '                for (int i = 0; i < 3; ++i) {\n' +
      '                    std::string write_why;\n' +
      '                    if (false && !d3d9::writeRenderState(cpu, dev.state, ids[i], values[i], &write_why)) {' +
      '  // 变异：Begin 不再设 SrcBlend/DestBlend',
    guard: 'ctest:d3dx9-sprite-blend',
    ctest: 'd3dx9-sprite-blend',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9-sprite-blend',
    what:
      'sprite-begin-alphablend-state-writes：`Begin(ALPHABLEND)` 不再写 27/19/20（禁掉那三句 ' +
      '`writeRenderState`）⇒ 普通批次读到引擎残留的 `ONE/ZERO` ⇒ d3dx9-sprite-blend 的' +
      '"接管与恢复"（`19==5` / `20==6`）与"像素回归"（透明 texel 把背景写成黑）当场红',
  },

  // ── 句柄表的 payload 引用计数（`releasePayload` 不再扫全表；守卫 = CTest `sync-ext`）──
  //   ★ 代表"**关闭时机**判据被去掉"这一类错：`DuplicateHandle` 让两条句柄指向**同一个** payload，
  //     合同是"关一个**不销毁**、最后一个才销毁"。旧实现靠"再扫一遍全表找同 payload 的活句柄"，
  //     新实现靠 `add()` 时 +1、`releasePayload()` 里 -1 的计数。
  //     变异 = 计数分支退化成**无条件 destroy** ⇒ 关掉原件就把共享对象 delete 了，
  //     副本句柄从此指着已释放的内存（`SetEvent` 读野对象 / 第二次 close 再 free 一次）。
  //   ★ 为什么守卫是 `sync-ext` 的 `duplicate-handle`：它就是这条合同的原件（关 h1 后 h2 仍要能
  //     `SetEvent` / `WaitForSingleObject`）⇒ 该用例的断言（`f.ok`）当场红。
  //   ★ 同一语义面另由 `mechanism` 的 `handle-table-payload-refcount` 钉住（纯表、不启动 CPU）：
  //     无条件 destroy 会让"前两次 release 的 destroy 计数必须 =0"当场红。
  {
    file: 'apps/emulator-lift/src/runtime/handles.cpp',
    from:
      '    if (count <= 1u) {\n' +
      '        if (it != table.payload_refs_.end()) table.payload_refs_.erase(it);\n' +
      '        if (entry->destroy) entry->destroy(entry->payload);\n' +
      '    } else {\n' +
      '        it->second = count - 1u;\n' +
      '    }',
    to:
      '    // 变异：无条件 destroy（不看还有没有别的活句柄指着它）\n' +
      '    (void)count;\n' +
      '    if (it != table.payload_refs_.end()) table.payload_refs_.erase(it);\n' +
      '    if (entry->destroy) entry->destroy(entry->payload);',
    guard: 'ctest:sync-ext',
    ctest: 'sync-ext',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-sync-ext',
    what:
      'releasePayload 的引用计数分支退化成**无条件 destroy** ⇒ 关掉 `DuplicateHandle` 的原件就把共享对象' +
      '销毁了（副本句柄留野指针 / 再 close 一次 double free）⇒ sync-ext 的 duplicate-handle 当场红；' +
      '同一变异也会让 mechanism 的 handle-table-payload-refcount（前两次 release 的 destroy 计数必须 0）红',
  },

  // ── C0 能力表：`hello` / `caps=` / `controlOpName` 三处同源（`plugin-runtime.md` §4.9 / §5 C0）──
  //   ★ 为什么是这两条、且各代表一类：
  //     ① **表少一项** ⇒ `hello` / `caps=` / `controlOpName` 同时少一项。`caps=` 是**唯一没有 CTest
  //        覆盖**的面（`hello` 有 `tests/control_endpoint.cpp` 的逐字断言，`caps=` 连一条都没有 ——
  //        这正是它从 9 项漂到 6 项还活了很久的原因）⇒ 只有静态守卫能证明"caps= 真的跟着表走"。
  //     ② **hello 没枚举全表**（循环从第 1 项开始）⇒ 表 / caps= 都对，只有运行期 `hello` 少一项。
  //        静态守卫**不会**红（它只断言"hello 从表生成"）⇒ 这条只能由 CTest 抓，正好点明
  //        "hello 的内容有运行期那条腿兜着、caps= 没有"这个事实上的分工。
  //   ⛔ 不给每个能力各配一条（`AGENTS.md` §5.3：每类挑一条代表）。

  // ── 插件运行时 C1c：`EditSink` 的**立即**写（`plugin-runtime.md` §4.4a / §4.5）──
  //   ★ 代表"Edit 被排在 Input 后面"这一类**静默**偏离：合同 §4.4 明文是 `read → edit → input`
  //     且 `ctx.edit.global.set` **同步立即**（暂停 / 控制点也可）。改成"写进队列（延迟）"之后：
  //     回执仍然 `accepted`、没有任何报错，只是**同一个回调里紧接着的读回**拿到旧值 ——
  //     插件的 `global.get → |mask → global.set → 再看一眼` 会静默地读到过期数据。
  //   ★ 红点 = `trigger-runner/global-read-modify-write-click` 的"同拍读回 0x1210 / 0x1310"与
  //     "槽里是 ENC(新值)"。★ 这条**必须**落在 C++ 里：静态词表看不见"延迟一拍"。

  // ── 插件运行时 C1a/b/c 的**形状**守卫：`tools/test/core-shape.test.mjs`（`plugin-runtime.md` §6 行 1 / 5）──
  //   ★ 为什么这条是**纯静态**（无 `buildDir` / `ctest` / `buildTarget`）：被判据本身就是"核心源码文本里
  //     有没有长出配方 VM 的形状"——它读的是**源码文本**，不是任何 exe 的行为。⇒ 施加一处源码变异、
  //     跑一次 `node --test`（~1 s）就够；⛔ 不要为了"跟别的条目一样"给它挂一个 CTest（那会白建两遍）。
  //   ★ 为什么落在 `begin()` 的第一行：`core-shape` 扫的是白名单文件的**全部代码行**，加在哪个函数里都
  //     一样会被扫到；选 `begin()` 开头是因为它后面那行 `handler_ = &handler;` 是当前源码里**唯一**的
  //     子串（`from` 必须能唯一定位，否则变异会施加到别处 / 施加不上）。
  //   ★ 为什么变异是一行**合法 C++**：这条自检证明的是"代码里多出一个 `next_` 就会被点名"，
  //     ⛔ 不是"文件被写坏就会报错"（那不是守卫，是编译器）。

  // ── C2a：首点的 `sampleNow`（`c2-decisions.md` D-C2-10）───────────────────────────────────
  //   ★ 代表"第一个读点只 `begin` 不采样"这一类错：`IntentExecutor::atPoint` 的早退在 **② 之后**
  //     （没有 armed trigger 时**根本没采样**）⇒ 少了这一行，`start` 里的 `ctx.now` 是空对象，
  //     而 Input 的 staged 语义**完全不变** ⇒ 只有"start 读 now"的断言能看出来（静默）。
  //   ★ 反证过：把这一行删掉，`plugin-runtime` 的 `plugin/start-now-and-staged-input` 红
  //     （JS 侧 `ctx.now.pos` 期望 4660，拿到 `undefined` ⇒ `ctx.fail`）；`plugin/start-now-requires-sample`
  //     那条反向断言也会失去意义（它靠"期望值不对"来证明 now 真的被读到）。

  // ── C2b：`ctx.draw` 的不支持 style 字段（`c2-decisions.md` D-C2-3）─────────────────────────
  //   ★ 代表"声明了却静默忽略"这一类错：`stroke`/`width`/`alpha`/`align` 在 `Element` 里没有
  //     表示（`ui/element.h` 只有 fill/color/bold/z）⇒ 忽略掉的话插件**照样拿到 true**、
  //     只是画出来的东西少一圈描边 / 少一层透明度，**没有任何症状**（除非有人逐字段比对）。
  //   ★ 变异把拒绝分支变成永不进入（`blocked[i] == nullptr` 在循环里恒假）⇒ `render` 返回 true
  //     ⇒ `plugin-runtime` 的 `plugin/ui-draw-bad-style` 的"必须抛"一侧红。

  // ── C2b-2：插件脚本接进窗口叠层 host（`present_sdl::adoptOverlayScript`）─────────────────
  //   ★ 代表"接进来了但每帧仍画旧脚本 / 什么都不画"这一类错：`drawOverlay` 的脚本选择一旦退回
  //     "只认 owned `ui_script`"，`adoptOverlayScript` 已经把 owned 丢掉 ⇒ 本帧没有脚本 ⇒
  //     `drawOverlay` 失败、叠层被 `disableOverlay` 关掉。症状**静默**：exit 仍 0、
  //     readout 仍 `render=yes` / `run=done`，只有窗口像素能看出来（`present_sdl.cpp` 的
  //     `activeUiScript()` 是 adopted 优先的**唯一**落点）。
  //   ★ 反证过（2026-11-20 / mac arm64）：施加这一处 ⇒ `plugin-overlay` 的 `render-up` /
  //     `render-down` 红（像素回到 guest 色、`overlayEnabled()` 仍是 true 之前就被关）。
  {
    file: 'apps/emulator-lift/src/runtime/present_sdl.cpp',
    from: '        return adopted_script != nullptr ? adopted_script : ui_script.get();\n',
    to: '        return ui_script.get();  // 变异：adopt 进来的插件脚本永远不被画\n',
    guard: 'ctest:plugin-overlay',
    ctest: 'plugin-overlay',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-overlay',
    what:
      '`drawOverlay` 只认 owned `ui_script`（adopt 的插件脚本被丢掉）⇒ `plugin-overlay` 的 ' +
      '`render-up` / `render-down` 红（叠层不画、像素回到 guest 色；exit 仍 0）',
  },

  // ── A′：`%st` 别名 `cpu_`（`p2-design.md` §1 / §5-4、6）──────────────────────────────────
  //   ★ 代表"别名判据写反 / 被删掉"这一类错：`regsAliasCpu` 是 `liftShimCommon` 与 `lift_one`
  //     共用的**唯一**判据。无条件 true ⇒ AOT 臂的跳过是正确的，但非别名调用方（生成物夹具 /
  //     音频 feeder 用真 `LiftRegs`）也在**过期寄存器**上执行、结果丢掉 ⇒ 静默错值。
  //   ★ 承重守卫 = `lift-ir-shim`：它用真 `LiftRegs`（`tests/lift_ir_shim.cpp`）并断言探针写的
  //     EDX（`kProbeEdx`）被**整块回读**带回 —— 正是"整块回读必须真的发生"的判据。
  //   ★ 反证过（2026-11-20 / mac arm64）：施加这一处 ⇒ `lift-ir-shim` 红（CTest 退出码非 0）。
  //   （⛔ 不用"把 eip/eflags 换回去"当变异：那是编译错，证明力弱。）

  // ── `ctx.config`：保留名拒绝（`__proto__` / `prototype` / `constructor`）────────────────────
  //   ★ 代表"域 id / key 的保留名检查被删"这一类错：JSON 解析本身不危险（nlohmann 是数据树），
  //     但 `all()` / `get()` 要把值装回 JS 对象 —— 少了这条，`__proto__` 这类 key 会从"API 拒绝"
  //     退化成"能写进去、只是看不见"（`proto-key` 是唯一点它的用例）。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_config.cpp',
    from: '    return name == "__proto__" || name == "prototype" || name == "constructor";',
    to: '    return false;  // 变异：保留名不再拒绝',
    guard: 'ctest:plugin-config',
    ctest: 'plugin-config',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-config',
    what:
      '域 id / key 不再拒绝 `__proto__` / `prototype` / `constructor` ⇒ `plugin-config` 的 `proto-key` 红',
  },

  // ── `ctx.config`：未知域内键保留（前向兼容）───────────────────────────────────────────────
  //   ★ 代表"set 时把域对象重建成只有本次写的 key"这一类错：**没有任何症状** —— 链照样跑、
  //     readout 照样 `run=done`，只是用户 / 别的插件写在同域里的键被静默擦掉。
  //     `unknown-preserved` 是唯一点它的用例（预置 `unknown` 键 + flush 后二次装载读）。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_config.cpp',
    from: '    dom[key] = toJson(value);',
    to:
      '    dom = json::object();  // 变异：域对象重建（未知域内键被丢掉）\n' +
      '    dom[key] = toJson(value);',
    guard: 'ctest:plugin-config',
    ctest: 'plugin-config',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-config',
    what:
      '`set` 把域对象重建成只有本次写的 key（未知域内键静默丢失）⇒ `plugin-config` 的 ' +
      '`unknown-preserved` 红（flush 后二次装载读不到预置的 `unknown`）',
  },

  // ── `ctx.config`：flush 只看 dirty（无新写不重写）─────────────────────────────────────────
  //   ★ 代表"每次都写一遍"这一类错：`set` 不写盘那条仍绿；`flush-on-callback` 用**删文件后再
  //     flush（没有新写）⇒ 文件必须仍不存在**来钉它 ⇒ 无视 dirty 会把文件重建出来（红）。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_config.cpp',
    from: '    if (!s.dirty || s.gave_up || !s.available) return;',
    to: '    if (s.gave_up || !s.available) return;  // 变异：无视 dirty（没有新写也重写）',
    guard: 'ctest:plugin-config',
    ctest: 'plugin-config',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-config',
    what:
      '`flushIfDirty` 无视 dirty（每次调用都重写同一份）⇒ `plugin-config` 的 `flush-on-callback` 红' +
      '（删掉文件后再 flush，文件被重新建出来）',
  },

  // ── D5：2 ms 判据读**CPU 钟**（`CallbackDiag::js_cpu_ns`），不是墙钟 ─────────────────────────
  //   ★ 代表"钟换了、判据没换"这一类错：`js_cpu_us` 照旧打，但 `js_late` 仍拿 `js_ns` 比 ⇒
  //     被 OS 抢占 / 被挂起的回调又被诬告（缺陷 REQ-01M7VVDV69MJXRHNDGR50H7VHC 原样复发），
  //     而**普通回调**（CPU≈墙钟）全绿 ⇒ 只有"墙钟超 2 ms、CPU 远小于 2 ms"的对照用例能看出来。
  //   ★ 承重守卫 = `plugin-runtime` 的 `plugin/callback-wall-only`：宿主线程把 JS 体挂起 6 ms
  //     （`SuspendThread`）⇒ 墙钟 6 ms、CPU 只几十 µs；判据退回墙钟就**必须**红。
  //   ★ 反证过（2026-11-21 / win32）：施加这一处 ⇒ `plugin-runtime` 红；还原后绿。

  // ── `[present-readback]` Phase A：needs 谓词漏 `--dump-frame`（`d3d9.cpp` 的 want_guest）─────
  //   ★ 代表"回读的消费者少接一个"这一类错：`want_guest` 漏掉 `!dump_path.empty()` ⇒ `--dump-frame`
  //     那一帧**不下载**（materialized=false）⇒ dump 写成旧帧 / 被现实现拒写。旧判据
  //     （`tests/aot_overlay.cpp` 的两次 dump 对照）会**两边都旧、照绿**，所以承重守卫是新用例
  //     `present-readback/gate-dump-fresh`（BMP 像素必须是本帧 sentinel）。
  //   ★ 反证过（本机 / mac arm64）：`node tools/mutate-check.mjs --match present-readback` ⇒ 红。
  {
    file: 'apps/emulator-lift/src/runtime/d3d9.cpp',
    from:
      '    const bool want_guest = eager || want_hash || !dump_path.empty() ||\n' +
      '                            (sink != nullptr && sink->needsGuestPixels()) ||\n' +
      '                            m->presenter().wantsGuestPixels();',
    to:
      '    // 变异：needs 谓词漏掉 --dump-frame（那一帧不回读 ⇒ dump 写旧帧 / 被拒写）\n' +
      '    const bool want_guest = eager || want_hash ||\n' +
      '                            (sink != nullptr && sink->needsGuestPixels()) ||\n' +
      '                            m->presenter().wantsGuestPixels();',
    guard: 'ctest:present-readback',
    ctest: 'present-readback',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-present-readback',
    what:
      'needs 谓词漏 `!dump_path.empty()` ⇒ `--dump-frame` 那一帧不下载（dump 写旧帧 / 被拒写）⇒ ' +
      '`present-readback/gate-dump-fresh` 的 BMP sentinel 断言红',
  },

  // ── SurfaceArena 容量 / AGERC fallback base（2026-11-20 · SAVE07 战斗 `resource-exhausted`）───────
  //   ★ 代表"抬 arena 容量却没搬 AGERC fallback base"这一类错：arena 的上界一抬就吃掉旧的
  //     `0x30000000` ⇒ `loadAgercModule` 的 `fits()` 拒 ⇒ **启动即响亮报错**（看起来像"扩容把启动搞坏了"）。
  //   ★ 守卫 `apps/emulator-lift/tests/region_layout.cpp`（CTest `region-layout`；pure / 顶层无条件注册）
  //     只钉**关系**：所有命名区间两两不相交 + AGERC fallback base 不在任何区间里且 ≥ arena 上界。
  //   ★ 变异形态选"把 fallback base 改回 0x30000000"，⛔ 不是"把 arena 缩回 128 MiB"：arena 缩小时
  //     fallback base 仍在 arena 外 ⇒ 那不是布局错误、只是容量不够（容量是读数、不作断言，见 AGENTS.md §10）。
  {
    file: 'apps/emulator-lift/src/runtime/image.h',
    from: '    std::uint32_t agerc_fallback_base = 0x40000000u;',
    to: '    std::uint32_t agerc_fallback_base = 0x30000000u;  // 变异：落回 arena 里（[0x28000000,0x38000000)）',
    guard: 'ctest:region-layout',
    ctest: 'region-layout',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-region-layout',
    what:
      'AGERC 的 fallback base 改回 0x30000000 ⇒ 落进 arena [0x28000000,0x38000000) ⇒ ' +
      '`region-layout/agerc-fallback-outside` 红（"落进了 arena" + "base < arena 上界"两条），' +
      '`region-layout/shape` 与 `-pairwise-disjoint` 不受影响（arena 与其余区间仍不相交）',
  },

  // ── `[present-readback]` Phase B：`SdlWindow` 漏了 color clear 的转发（`present_sdl.cpp`）──────
  //   ★ 为什么这一条是**这一类错**的代表：`SdlWindow` 是 `GpuRaster` 的转发壳，每加一个虚函数它就要
  //     再转发一次。漏了不会编译红、不会报错、不改像素、**所有既有测试全绿** —— `d3d9::clear` 以为
  //     "清色已交给 GPU"，而后端基类实现是 no-op ⇒ 目标与 guest 一起丢掉这次清色
  //     （`REQ-01M73P3GXW22Y467YGYPQSM571` 的 Live2D 整层丢失就是这个形状）。
  //   ★ 守卫选 `gpu-batch/color-clear-forwarded`（pure / 顶层注册）：它经 `setGpuRasterForTest` 注入
  //     替身，**必须**走壳才看得见"漏转发"。直连后端（`m.setGpuRaster(&mock)`）是抓不到的。
  //   ★ 不选 `:1118` 提前返回那一条：那只证明真后端/`gpu-raster` 会红，而它需要 GPU 设备
  //     （无 GPU 的机器上 SKIP 77 ⇒ 变异自检会变成"不可判定"）。

  // ── 2026-11-27：C3 的 `runRecipe` 左边界变异随守卫一起删 ──
  //   守卫是 `ctest:recipe-driver-parity`（含 12 份 `.plan` 的逐条 replay）；按用户裁决
  //   `REQ-01M875NDRETPPNN68VCE3VMCT1`（`--input-plan` / `.plan` 整体退役），该 CTest 本批删除。

  // ── 2026-11-27：配方等待策略变异随守卫一起删 ──
  //   守卫 `tools/test/recipe-wait-policy.test.mjs`（`scripts/recipes/*.plan` 的 wait 白名单）
  //   只对 `.plan` 有意义 ⇒ 与本批的 `--input-plan` 退役一起删除（`.plan` 文件本身下一批删）。

  // ── 脚本位置集中化：lib 里又出现裸 `0x…` 位置字面量（`scripts/plugins/lib/script-positions.ts`）──
  //   ★ 这一类错长什么样：某次调试把"从 trace 抄来的区间"直接写进消费方（`save.js` / 场景文件），
  //     于是同一段读数有两份真源；改一处、另一处静默过期 ⇒ 门不命中 / 点击被吞，表现成偶发
  //     `gate timeout`，而**链照样能跑**（只看 `run=done` 抓不到）。
  //   ★ 守卫 = `tools/test/script-map.test.mjs`（`node --test`，pure；剥注释后扫 `0x…`）。
  //     ⛔ 不选"改某个坐标 / 改某个门的值"当变异：那会被 CTest 的坐标断言先抓住，
  //       证明不了"裸写字面量"这条规则本身会红。
  {
    file: 'apps/emulator-lift/scripts/plugins/lib/save.ts',
    from: 'const DEFAULT_GATE_TIMEOUT_MS = 30000;',
    to:
      'const BARE_0X9F8 = 0x9F8;  // 变异：裸写位置字面量（绕过 script-positions.js）\n' +
      'const DEFAULT_GATE_TIMEOUT_MS = 30000;',
    guard: 'tools/test/script-map.test.mjs',
    what:
      '往 `save.ts` 里塞一个裸 `0x9F8` 常量 ⇒ `script-map/no-bare-hex` 红' +
      '（"位置只有一个数字真源"被绕过；而这条链照旧能跑完 ⇒ 只看 run=done 的断言抓不到）',
  },

  // ── 同一守卫的另一半：**routes/ 里的路由入口**也必须被扫到（2026-11-28 插件布局 v2）──
  //   ★ 为什么单列一条：`script-map` 扫根 + `lib/` + `lib/scene/` + `routes/`，只证明 `lib/` 会红
  //     **证明不了** `routes/` 被扫（漏扫 routes ⇒ 路由入口里的裸字面量静默通过，而库那条变异
  //     照旧红 ⇒ 看起来"守卫好的"）。
  {
    file: 'apps/emulator-lift/scripts/plugins/routes/scenario-save07-battle.ts',
    from: 'import { bootToTitle } from "../lib/boot-to-title.ts";',
    to:
      'const BARE_0X579C = 0x579C;  // 变异：路由入口裸写位置字面量（绕过 lib/script-positions.ts）\n' +
      'import { bootToTitle } from "../lib/boot-to-title.ts";',
    guard: 'tools/test/script-map.test.mjs',
    what:
      '往 `routes/scenario-save07-battle.ts` 塞一个裸 `0x579C` 常量 ⇒ `script-map/no-bare-hex` 红' +
      '（`routes/` 确实被 `script-map` 扫到；别靠 `lib/save.ts` 那条变异冒充"routes 也扫了"）',
  },

  // ── S1：`--plugin <id>` 的歧义判据（`== 1` → 非空就取第一个）─────────────────────────────
  //   ★ 这一类错长什么样：两个白名单根里都有 `<id>.js` 时**静默取第一个**（发行/开发谁先谁赢），
  //     用户装了另一份同名文件 ⇒ 装错脚本而**没有任何症状**（readout 里只有 path）。
  //   ★ 守卫 = `ctest:plugin-resolve` 的 `resolve/id-both-roots-ambiguous`（pure，顶层无条件注册）。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_search.cpp',
    from: '    if (result.hits.size() == 1) {',
    to: '    if (!result.hits.empty()) {  // 变异：歧义时静默取第一个',
    guard: 'ctest:plugin-resolve',
    ctest: 'plugin-resolve',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-resolve',
    what:
      '`resolvePluginSpec` 的命中判据 `size() == 1` → `!empty()`（两根都命中时静默取第一个）⇒ ' +
      '`resolve/id-both-roots-ambiguous` 红：`status` 不再是 `Ambiguous`（变成 `Ok` 且 `path` = 第一个命中；' +
      '`hits` 仍有 2 条 —— 红在**分类**，不在命中计数）',
  },

  // ── S2：保留 id `hud` 的**遮蔽判据**（用户插件根里的 hud.js 必须 exit 2）──────────────────
  //   ★ 这一类错长什么样：`--overlay` / `--plugin hud` 在用户根里放了 `hud.js` 时**静默装内置件**
  //     （用户以为装的是自己那份）或**静默装用户那份**（内置 HUD 被换掉）——两者都没有像素症状。
  //   ★ 守卫 = `ctest:plugin-resolve` 的 `resolve/hud-shadowed-{exe,dev}-root`（pure）。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_search.cpp',
    from: '        if (!result.hits.empty()) {\n            result.status = PluginResolveResult::Status::ReservedShadowed;',
    to: '        if (false) {  // 变异：遮蔽判据被绕过（继续走保留根 = 静默换源）\n            result.status = PluginResolveResult::Status::ReservedShadowed;',
    guard: 'ctest:plugin-resolve',
    ctest: 'plugin-resolve',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-resolve',
    what:
      '`resolvePluginSpec` 的保留 id 遮蔽检查 `if (!result.hits.empty())` → `if (false)` ⇒ ' +
      '`resolve/hud-shadowed-exe-root` / `resolve/hud-shadowed-dev-root` 红：`status` 不再是 ' +
      '`ReservedShadowed`（变成 `Ok` + 内置保留根路径 —— 用户文件被静默遮住）',
  },

  // ── BUG-38：屏幕→NDC 的 **D3D9 半像素**（`kD3d9PixelCenterBias`）──────────────────────
  //   ★ 这一类错长什么样：D3D9 的像素中心在**整数**格点上（MSDN「Coordinate Systems
  //     (Direct3D 10)」的差异段：「In Direct3D 9, pixel centers are at integer locations.」），
  //     而 SDL_GPU 的光栅器（D3D12 / Metal / Vulkan）的像素中心在 (i+0.5, j+0.5)。
  //     少了这半像素 ⇒ **1:1 的 RT 往返不再恒等**（合成那一跳多采半个 texel：糊 + 偏 0.5 px）。
  //     ⚠ 稳定帧**看不出来**（只有一跳、误差恒定）⇒ 只看场景截图的判据抓不到；缺陷史见
  //     `docs/03-emulator/defects.md#BUG-38`。
  //   ★ 守卫 = `ctest:d3d9-pipeline-gpu` 的 `d3d9p/rt-roundtrip-identity`（顶层无条件注册 ⇒ pure
  //     档；真 GPU 臂，无设备 ⇒ SKIP 77 = 本机"不可判定"，⛔ 不是假绿）。
  {
    file: 'apps/emulator-lift/src/runtime/d3d9_gpu.cpp',
    from: 'constexpr float kD3d9PixelCenterBias = 0.5f;',
    to: 'constexpr float kD3d9PixelCenterBias = 0.0f;',
    guard: 'ctest:d3d9-pipeline-gpu',
    ctest: 'd3d9-pipeline-gpu',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9-pipeline',
    what:
      '`kD3d9PixelCenterBias` 0.5 → 0（屏幕→NDC 丢掉 D3D9 的半像素）⇒ ' +
      '`d3d9p/rt-roundtrip-identity` 红：(a) 直画与 (b) RT 往返都与源 texel 4096/4096 不等、' +
      '(b) vs (a) 3968/4096 不等（多糊一次）；而稳定帧 / 场景截图**看不出来**',
  },

  // ── 同一批：`ID3DXSprite::Begin` 的采样器常量（`kSpriteBeginMagMin`）────────────────────
  //   ★ 这一类错长什么样：`Begin` 按 MSDN 把 8 个 stage 的采样器写成 MAG/MIN =
  //     `kSpriteBeginMagMin`。本线声明 `MaxAnisotropy = 1` ⇒ 走 LINEAR 分支（`static_assert`
  //     就在常量上方钉住这个前提）。写成 POINT ⇒ 采样变成最近邻 ⇒ **pure 臂的采样器合同**
  //     当场红 8 条（Begin 后读回的 MAG/MIN 不是 LINEAR / 各 stage 一致 / Save-Restore 往返…）。
  //   ★ 守卫 = `ctest:d3dx9`（顶层无条件注册 ⇒ pure 档；不碰 GPU / 资产，比同一处的 GPU 臂
  //     `d3dx9-gpu` 便宜且可靠 —— 后者没设备时 SKIP 77，只能记「不可判定」）。

  // ── 同一批：`ID3DXSprite::Draw` 的**顶点偏置**（`kD3dxSpriteVertexBias`）────────────────
  //   ★ 这一类错长什么样：D3DX 的 `pPosition` 是**像素位置**，而 `Draw` 生成的四角是像素**边界**
  //     坐标 ⇒ 四角再减 0.5（与 `d3d9_gpu.cpp` 的 `kD3d9PixelCenterBias` 成对：两者相加在光栅器
  //     侧正好相消）。偏置置 0 ⇒ 整层 sprite 偏半像素（与 BUG-38 在 Fade 路上的形态同形）。
  //   ★ 判据**只能**落在真 GPU 臂：默认臂的 sprite 是"记账 + 跳过"，一个像素都不写 ⇒ 那里的
  //     断言对这条变异天然看不见。守卫 = `ctest:d3dx9-gpu`（顶层无条件注册 ⇒ pure 档；
  //     无设备 ⇒ SKIP 77 = 本机「不可判定」，⛔ 不是假绿）。
  {
    file: 'apps/emulator-lift/src/runtime/d3dx9_sprite.cpp',
    from: 'constexpr double kD3dxSpriteVertexBias = 0.5;',
    to: 'constexpr double kD3dxSpriteVertexBias = 0.0;',
    guard: 'ctest:d3dx9-gpu',
    ctest: 'd3dx9-gpu',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3dx9',
    what:
      '`kD3dxSpriteVertexBias` 0.5 → 0（`ID3DXSprite::Draw` 的四角不再减半像素）⇒ ' +
      'GPU 臂 `d3dx9/sprite-vs-rhw-quad` 红（64 个 texel 里 63 个不等：整层 sprite 偏半像素）；' +
      '默认臂的 sprite 不写像素 ⇒ 只有真 GPU 臂看得见',
  },
  // shim-fast（2026-11-23）：删掉 `d3d9Log` 的可见性门（最容易发生的一次"优化回退"）。
  //   守卫 = `tools/test/shim-fast-shape.test.mjs`（源码形态，`node --test`，不编 C++ ⇒ 便宜）。
  //   红的是"函数体里 logVisible 必须在 snprintf 之前"那一条：默认 warn 下 Info 不可见，
  //   没有门 ⇒ 每次 `SetRenderState` 又白做一次前缀 snprintf（读数见 `.tmp/shim-fast/report.md`）。
  {
    file: 'apps/emulator-lift/src/shims/d3d9.cpp',
    from: '    if (!logVisible(LogLevel::Info, LogD3d9)) return;\n',
    to: '',
    guard: 'tools/test/shim-fast-shape.test.mjs',
    what:
      '删掉 `shims/d3d9.cpp` 的 `d3d9Log` 可见性门（默认档每次 SetRenderState 又白拼一次日志前缀）⇒ ' +
      '`shim-fast-shape` 的"logVisible 在 snprintf 之前"断言红',
  },
  // vfs-cache（2026-11-23）：只读安装树**内容缓存**的命中路径少搬 1 字节
  //   （`.tmp/vfs-cache/report.md`；守卫 = `file-io` 的新用例 `vfs-read-cache-parity`）。
  //   ★ 代表"命中返回的字节 / 长度与不缓存不一致"这一类错：**只有缓存命中那一趟**会红
  //     （关档的同一段断言照旧绿）⇒ 红得很干净，不会把"缓存被关掉"误判成"守卫在测缓存"。
  //   ★ 为什么是合法 C++：这条自检证明的是"命中少搬一字节会被点名"，⛔ 不是"文件被写坏就报错"。
  {
    file: 'apps/emulator-lift/src/shims/kernel32_file.cpp',
    from: '        const std::size_t got = static_cast<std::size_t>(left < n ? left : n);\n',
    to:
      '        std::size_t got = static_cast<std::size_t>(left < n ? left : n);\n' +
      '        if (got > 0) --got;  // 变异：内容缓存命中少返回 1 字节\n',
    guard: 'ctest:file-io',
    ctest: 'file-io',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-file-io',
    what:
      '只读安装树内容缓存的命中路径**少搬 1 字节**（`ReadFile` 的 `got` 减 1）⇒ `file-io` 的 ' +
      '`vfs-read-cache-parity` 红（命中那趟 nread=255 / 字节不等；关档的同一段断言仍绿）',
  },
  // ── 构建期库内建（2026-11-24）：`_memcpy` 闸门的 committed 检查 ──────────────────────
  //   ★ 代表"闸门少一条形状判据"这一类**静默**失效：未提交页在 guest 可见状态上观察不到
  //     （放过去就会替 guest 搬一段未提交内存 ⇒ 把 fault 掩盖成"部分拷贝"）。
  //     守卫 = `ctest:lift-intrinsics`：夹具直接断言 `memcpyGatePlan(...).why == Uncommitted`，
  //     去掉 committed 检查后它当场红，并点名"未提交页（dst/src）没被 decline"。
  {
    file: 'apps/emulator-lift/src/runtime/lift_intrinsics.cpp',
    from:
      '    if (!cpu.mem->committed(dst, static_cast<std::size_t>(n)) ||\n' +
      '        !cpu.mem->committed(src, static_cast<std::size_t>(n))) {\n' +
      '        plan.why = IntrinsicWhy::Uncommitted;\n' +
      '        return plan;\n' +
      '    }',
    to: '    // 变异：去掉 committed 检查（未提交页会被当成 Ok）',
    guard: 'ctest:lift-intrinsics',
    ctest: 'lift-intrinsics',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-intrinsics',
    what:
      '把 `_memcpy` 闸门的 committed 检查去掉 ⇒ 未提交页没被 decline（`lift-intrinsics` 的 ' +
      '"未提交页（dst/src）没被 decline" 断言当场红）',
  },
  // ── emit-edges（2026-11-24）：D1 把"同分量的块"改回派发出口 ─────────────────────────────
  //   ★ 这一类错长什么样：`FnEmit::labelFor` 里少一条"同分量块 ⇒ `%bb_<EA>`"的分支 ⇒ 本可以
  //     `br` 到**同一个 `define` 里的块**的边又变回 `ret i32 <EA>`（回 trampoline 再派发回来）。
  //   ★ 为什么它必须有一个**形状**守卫：改回派发之后 **guest 可见语义一个字都不变**
  //     （`exit` / `stop @ EA` / arena 三元组 / `table misses` 逐位相同，只是每走一次多付一整圈
  //     prologue + switch 树 + epilogue ⇒ 慢），所以五项指纹 / 差分 / 端到端 ctest 全绿；
  //     会红的只有"这条边发成了什么"。守卫 = `ctest:lift-emit-edges`（合成分量图 + IR 文本断言，
  //     顶层无条件注册 ⇒ pure 档；不读 PE / `.lst` / clang ⇒ 毫秒级）。
  //   ★ 读数侧：`.tmp/emit-edges/report.md`（1,897 处同分量出口 ⇒ 0；`iter` 与 `lift` 的 A/B）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '    if (localBlockEdge(ea)) return "%bb_" + hexEa(ea);\n',
    to: '',
    guard: 'ctest:lift-emit-edges',
    ctest: 'lift-emit-edges',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-emit-edges',
    what:
      '删掉 `FnEmit::labelFor` 的"同分量块 ⇒ 直连 `%bb_<EA>`"分支（D1 改回 `ret i32` 派发出口）⇒ ' +
      '`lift-emit-edges` 的 "`jcc` 目标 = 本分量入口 ⇒ 两个臂都直连" 断言红并点名 `bb_exit_401010`。' +
      '这条错**只影响速度**（每走一次多一圈 trampoline），guest 可见语义等价 ⇒ 只有形状断言抓得住它',
  },
  // ── s7-indirect（2026-11-24 / D4）：间接 `call` 又直接判死（判据 4 收回）──────────────────
  //   ★ 这一类错长什么样：`analyzeStructure` 的 ②-a 不再"记录间接 call"，而是恢复成
  //     "有间接 call ⇒ 整单元 self_ok=false"（= D4 之前的判据）。**运行期语义不变**
  //     （F 只是从宿主 call/ret 退回派发），所以差分 / 五项指纹 / 端到端全绿；
  //     会红的只有"F 在生成期还算不算 structured"。
  //     守卫 = `ctest:lift-s7-indirect` 的判据①（读生成那一趟的 `[S7 criteria]` / `[S7 downgrade]`），
  //     它同时打断 host-call 读数的 +1,395（读数见 `.tmp/s7-indirect/report.md`）。
  {
    file: 'apps/emulator-lift/src/aot/lift_struct.cpp',
    from:
      '                if (in.op == Op::Call && in.op0().kind != OpKind::Imm) {\n' +
      '#if LIFT_S7_RELAX_INDIRECT\n',
    to:
      '                if (in.op == Op::Call && in.op0().kind != OpKind::Imm) {\n' +
      '#if 0  // 变异：间接 call 又直接判死（D4 之前的判据）\n',
    guard: 'ctest:lift-s7-indirect',
    ctest: 'lift-s7-indirect',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-s7-indirect',
    what:
      '把 D4 的放宽关掉（②-a 里间接 call 又直接判死）⇒ F=00452FA0 回到 `[S7 downgrade]`、' +
      '`structurable` 2→1 ⇒ `lift-s7-indirect` 的判据①（生成期 structured）当场红；' +
      '这条错**只影响派发密度**（运行期语义等价，差分 / 五项指纹全绿）',
  },
  // ── s7-iat（2026-11-24 / Step 4）：IAT 清理字节一律当 0（= "无条件放宽"）───────────────────
  //   ★ 这一类错长什么样：`lift_struct.cpp` 的间接 `call` 分支**不查表**，直接把 callee 当成
  //     cdecl（清 0）。对 `USER32!SetCursor`（stdcall 1 ⇒ 清 4）这类槽，esp 会少记 4 ⇒
  //     该单元从"可结构化"变成"动态返回"。**运行期语义不变**（`emitRet` 弹的是 guest 真正的
  //     那一格 + 每个宿主 call 后都有 `%r == resume` 兜底）⇒ 差分会全绿，红只能来自判据。
  //     守卫 = `lift-s7-iat` 的 case 1（stdcall-1 记账）与 case 3（表写 Cdecl/0 ⇒ 期望 dynamic-return）。
  {
    file: 'apps/emulator-lift/src/aot/lift_struct.cpp',
    from: 's.esp = espAdd(s.esp, static_cast<std::int32_t>(row->cleanup));',
    to: 's.esp = espAdd(s.esp, 0);  // 变异：不查表，一律当 cdecl',
    guard: 'ctest:lift-s7-iat',
    ctest: 'lift-s7-iat',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-s7-iat',
    what:
      '把 IAT 的清理字节一律当 0（不查表）⇒ `lift-s7-iat` 的 case 1（stdcall-1 记账 ⇒ 该单元' +
      '可结构化）与 case 3（表写 Cdecl/0 ⇒ 期望 dynamic-return）当场红；这条错**只影响记账**' +
      '（运行期语义等价 ⇒ 差分 / 五项指纹全绿）',
  },
  // ── s7-noret（2026-12-01 / REQ-01M8QYD56FME3SM4KWRCZMZV4X）：no-ret 放宽的判据条件写反 ──────
  //   ★ 这一类错长什么样：③ 的 fixpoint 把 `!has_ret` 写成 `has_ret` ⇒ 有 guest `ret` 的单元
  //     反而不要求 callee（本该被放宽的无-ret 单元照旧被 callee 传染）⇒ `--noret-relax` 的 ON 档
  //     与 OFF 档同形，"放宽生效"的判据整体失效。**运行期语义不变**（判据只决定谁进 structured
  //     ⇒ 派发密度），差分 / 五项指纹 / 端到端全绿；红只能来自 `lift-s7-noret` 的 ON 档断言。
  {
    file: 'apps/emulator-lift/src/aot/lift_struct.cpp',
    from:
      '                if (ur != unit_ret.end() && !ur->second.has_ret) continue;  // 无 guest ret ⇒ 不要求 callee\n',
    to:
      '                if (ur != unit_ret.end() && ur->second.has_ret) continue;  // 变异：条件翻转（有 ret 的反而不要求 callee）\n',
    guard: 'ctest:lift-s7-noret',
    ctest: 'lift-s7-noret',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-s7-noret',
    what:
      '把 no-ret 放宽的判据翻转（`!has_ret` → `has_ret`）⇒ 无 guest `ret` 的 F 照旧被 callee 传染、' +
      '`--noret-relax` ON 档不再生效 ⇒ `lift-s7-noret` 的 `s7-noret/on`（F 必须 structured + ' +
      'host-call=1）当场红；这条错**只影响派发密度**（运行期语义等价 ⇒ 差分 / 五项指纹全绿）',
  },
  // ── s7-iat（2026-11-24 / Step 4）：`ret_cleanup` 不沿尾跳壳传递（design §2.3 收回）──────────
  //   ★ 这一类错长什么样：`004B60C0` / `004B6130` 这类"静态 call 一个 jmp 壳"的单元，
  //     壳（`004034C0`：`push ebp / mov ecx,[ecx+4] / pop ebp / jmp 0x497620`）自己没有 `ret`
  //     ⇒ 旧口径给它记 0 ⇒ 调用者的 `retn 4` 处 esp 停在 −4 ⇒ 永远"动态返回"。
  //     跑得通，只是派发更密 ⇒ 差分 / 五项指纹全绿；红只能来自 case 8（合成 T/X/F 三单元）。
  // ── C5 / C8（2026-11-25）：VFS 解析的两层记忆（安装树目录索引 / 正解析缓存）────────────────
  //   ★ 为什么这两条都要**专门的**变异：两层都是"只替代价"的记忆 ⇒ 破坏它们的典型形态（漏建一项 /
  //     不查代）在**语义**上可能一句话都不改（安装树只读时，索引漏掉的名字会被
  //     `lookupSegmentIndexed` 的精确 stat 兜住）⇒ 只有 `file-io` 新加的两条 case 抓得住：
  //     `vfs-dir-index-parity` 里有一条"**表里记下的条目数 == 目录里的条目数**"（那正是"隔一项
  //     建表"唯一可观察的形态），`vfs-resolve-cache-parity` 的写后读钉的是"删掉之后正表不许再答一次"。
  {
    file: 'apps/emulator-lift/src/runtime/vfs.cpp',
    from: '        table[foldAsciiKey(name)].push_back(DirEntry{name, is_dir});',
    to:
      '        if (((static_cast<unsigned char>(name.empty() ? 0 : name[0])) & 1u) != 0)  // 变异：约一半目录项不建表\n' +
      '            table[foldAsciiKey(name)].push_back(DirEntry{name, is_dir});',
    guard: 'ctest:file-io',
    ctest: 'file-io',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-file-io',
    what:
      '安装树目录索引**隔一项建表**（按名字首字节的奇偶丢掉一半）⇒ `file-io` 的 ' +
      '`vfs-dir-index-parity` 红（"目录索引没有把被探到的目录整个记下来"：表里条目数 < 目录条目数）。' +
      '⚠ 这条错**不改** resolve 结论（精确 stat 会兜住漏掉的名字）⇒ 只有"表的规模"那条断言抓得住',
  },
  {
    file: 'apps/emulator-lift/src/runtime/vfs.cpp',
    from:
      '    if (it->second.gen != path_cache_gen_) {\n' +
      '        // ★ 写后读的红线：影子 / AppData 被改过 ⇒ 这条宿主路径可能已经不是"先影子再安装树"\n' +
      '        //   该走的那一条了（⛔ 不拿旧结论回答）。\n' +
      '        positive_cache_.erase(it);\n' +
      '        return false;\n' +
      '    }',
    to: '    // 变异：正解析缓存**不查代**（旧代条目的宿主路径照样命中）',
    guard: 'ctest:file-io',
    ctest: 'file-io',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-file-io',
    what:
      '正解析缓存**不查代**（`lookupPositive` 删掉 `gen` 比较）⇒ `file-io` 的 ' +
      '`vfs-resolve-cache-parity` 的**写后读**红：`DeleteFileA` 之后那条正条目还活着 ⇒ ' +
      '再解析仍然成功（本该失败）',
  },
  {
    // ── 插件 `loadSave` 的翻页等待窗（★ 只判"链的判定"，不判游戏读数）──
    //   把 205 改回 60 ⇒ 窗从 ≈3.3 s 压到 ≈0.97 s（"1 拍 = 1 帧"那个错误单位换算的值）。
    //   守卫 = `tools/test/plugin-loadsave-page.test.mjs`（pure；不需要构建）。
    //   ★ 2026-11-28 P1-fix S1：常量从 1200（读点单位）按**实测 61.9 SAVE 回调/s** 重算成 205
    //     （同一 ≈3.3 s 墙钟）⇒ 这条变异体的 `from`/`to` 跟着改；判据 / guard 不变
    //     （该 guard 现在 9/9 红属 P3，见 P1 复审 S3 —— 本条目在 P3 之前都不可信）。
    file: 'apps/emulator-lift/scripts/plugins/lib/save.ts',
    from: 'const PAGE_STALL_LIMIT = 205;',
    to: 'const PAGE_STALL_LIMIT = 60;',
    guard: 'tools/test/plugin-loadsave-page.test.mjs',
    what:
      '翻页等待窗按错误单位换算成 60 个 SAVE 回调（≈0.97 s，只有 v1 的 1/3）⇒ 点击被吞时重试窗不够 ⇒ ' +
      '`page not reached (target 0, still 1)`（`turn` 提前重试、`turnr` 也等不到）',
  },

  {
    // ── 插件 `loadSave` 的**缺文件前置检查**（缺 `SAVE<NN>.DAT` ⇒ click 之前 finish(5)）──
    //   ★ 代表"前置检查被静默绕过"这一类错：删掉 `if (!st.exists)` 之后，缺文件仍照常点 LoadData，
    //     症状退回 30 s 门超时（与"点击被吞"混在一起）——整条链照样能跑、只看 `run=done` 的断言抓不到。
    //   守卫 = `tools/test/plugin-loadsave-page.test.mjs` 的 `loadsave-page/save-missing`（pure）。
    file: 'apps/emulator-lift/scripts/plugins/lib/save.ts',
    from: '    if (!st.exists) {\n',
    to: '    if (false) {  // 变异：缺文件不报\n',
    guard: 'tools/test/plugin-loadsave-page.test.mjs',
    what:
      '`loadSave` 的缺文件前置检查被短路（`if (!st.exists)` → `if (false)`）⇒ 缺 `SAVE<NN>.DAT` 时' +
      '照样点 LoadData，`save-missing` 红（有 click、没有 finish(5)）',
  },

  // ── COM trampoline 去税（2026-11-25 / REQ-01M86NP8R79FE25CSMMV86JE31）────────────────────
  //   ★ 这一类错长什么样：`dispatch` 在**热路径**上把 `MethodEntry` 的两个 `std::string` 拷进
  //     局部（`iface` 16 字符 / `name` 33 字符都超过 MSVC 的 SSO 15 ⇒ 每次 COM 方法调用两次
  //     堆分配 + 两次 free，而且都在锁内）。它**不改 guest 语义**、不崩、不黑屏 —— "跑得慢"
  //     不会有任何行为用例红（耗时不是语义），读数又只进 `.tmp/`（不进门禁）⇒ 判据只能是源码形态。
  //   ★ 守卫 = `tools/test/com-dispatch-shape.test.mjs`（pure、`node --test`、不编 C++ ⇒ 便宜）；
  //     红的是"dispatch 热路径不拷贝两个 std::string"那一条（`std::string` 与
  //     `iface/name = e->…` 两条断言同时命中）。行为侧的另一半（那条 Info 诊断仍要打得出）
  //     由 `mechanism` 的 `com-dispatch-unknown-this` 守，⛔ 不在这里重复。
  {
    file: 'apps/emulator-lift/src/runtime/com.cpp',
    from: '    const MethodEntry* e = methodByStubLocked(stub);\n',
    to:
      '    const MethodEntry* e = methodByStubLocked(stub);\n' +
      '    const std::string iface = e->iface;\n' +
      '    const std::string name = e->name;\n',
    guard: 'tools/test/com-dispatch-shape.test.mjs',
    what:
      '把 `iface = e.iface; name = e.name;` 加回 `ComRegistry::dispatch` 热路径（每次 COM 方法调用' +
      '两次堆分配 + 两次 free，且都在锁内）⇒ `com-dispatch-shape` 红（dispatch 体里又出现 ' +
      '`std::string` / 又从 `e` 拷 `iface`·`name`）',
  },

  // ── `field-point-visible` = **开关**（⛔ 不点鼠标 / ⛔ 不读档 / ⛔ 不自收口；2026-11-25 父级裁决）──
  //   ★ 代表"开关又变回自驱脚本"这一类错：在 `start` 里加一次 `ctx.input.click(0,0)` 之后，guest
  //     照常跑、readout 照常 `run=waiting`、`--time-limit` 照常收口 ⇒ **端到端那一半看不出来**
  //     （点击不写日志，也没有 guest 反应可判）。红点只能落在**静态契约**：剥注释后的代码里出现
  //     `ctx.input` ⇒ `plugin-field-switch` 的 `field-switch/static-contract` 当场点名。
  //   ★ 这就是为什么这条守卫必须两半都在：e2e 抓"自驱读档 ⇒ `boot:`/`load:` 行 + 不再常驻"，
  //     静态抓"静默的输入提交"（e2e 对后者是瞎的）。
  {
    file: 'apps/emulator-lift/scripts/plugins/field-point-visible.ts',
    // ★ 2026-11-28 P1 迁移后：v2 的常驻订阅是 `ctx.at({script,pos})`（v1 的
    //   `ctx.trigger.afterPosition(...)` 行已不存在）。只改 `from` / `to` 的**落点**，
    //   判据与 guard 一个字不动（仍是"`start` 里多一次 `ctx.input.click`"）。
    from:
      '        drawSub = ctx.at({ script: DRAWOBJ_SCRIPT, pos: DRAWOBJ_ENTRY_LO }, (tick, next) => {\n',
    to:
      '        ctx.input.click(0, 0);  // 变异：开关又开始点鼠标\n' +
      '        drawSub = ctx.at({ script: DRAWOBJ_SCRIPT, pos: DRAWOBJ_ENTRY_LO }, (tick, next) => {\n',
    guard: 'ctest:plugin-field-switch',
    ctest: 'plugin-field-switch',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-field-switch',
    what:
      '`field-point-visible` 的 `start` 里多一次 `ctx.input.click`（插在 DRAWOBJ 入口订阅之前）⇒ ' +
      '开关又开始驱动输入（guest 与 readout 都看不出症状）⇒ `plugin-field-switch` 的静态契约红' +
      '（剥注释后代码里出现 `ctx.input`）',
  },

  // ── `field-point-visible` 的**施加面**：只许补 `50ff9f` 的 bit0（2026-11-26 最终模型）──
  //   ★ 代表这一类错：又去写 bit2（旧实现 `|= 0x5`）。引擎每渲染帧 `SETOBJ` #2 `fill-zero` 后
  //     自己重算 bit1/bit2（已触发=动效、未采集=静态）⇒ 插件强加 bit2 会让**没采集过的点也动**
  //     （用户最早看到的就是这个）。症状只在画面上，日志仍显示 `patched=N`。
  //   ★ 红点落在 `plugin/field-switch-apply`：假 guest 的 slot3 是 `0x5`（已触发），要求它**保持** 0x5；
  //     变异后变成 `0x7` 当场红。
  {
    file: 'apps/emulator-lift/scripts/plugins/lib/guest-globals.ts',
    from: '        const after = (before | FIELD_OBJECT_DRAW_BIT) >>> 0;\n',
    to:
      '        const after = (before | FIELD_OBJECT_DRAW_BIT | 0x4) >>> 0;  // 变异：把 bit2 也强加上去\n',
    guard: 'ctest:plugin-runtime',
    ctest: 'plugin-runtime',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-runtime',
    what:
      '`forceFieldPointsVisible` 又置上 `50ff9f` 的 bit2（旧 `|=0x5` 语义）⇒ 未采集的点也放动效；' +
      '`plugin/field-switch-apply` 的 slot3（0x5，已触发）会变成 0x7 ⇒ 红',
  },

  // ── D4/S6：设置页的 number 钳制（`scripts/ui/settings-page.js`）──
  //   ★ 代表这一类错：把 `inc/dec` 直接写回 `value ± step`。页面上看不出症状（数字仍然变、
  //     回执仍然 applied），只有盘上出现 max 之外的值 —— 消费方再按自己的范围 throw ⇒ 插件下次
  //     起不来。`ui-settings-page` 的 `number-clamp-inc` / `number-clamp-dec` 直接判写回值。
  {
    file: 'apps/emulator-lift/scripts/ui/settings-page.js',
    from: '    if (out < item.min) out = item.min;\n    if (out > item.max) out = item.max;\n',
    to: '    // 变异：不做 min/max 钳制（inc/dec 直接写回 value ± step）\n',
    guard: 'ctest:ui-settings-page',
    ctest: 'ui-settings-page',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ui-settings-page',
    what:
      '去掉 `clampNumber` 的 min/max 钳 ⇒ `inc` 越过 max / `dec` 越过 min 直接写回越界值 ' +
      '（页面无症状，盘上坏值）⇒ `ui-settings-page` 的 `number-clamp-*` 红',
  },

  // ── 用户体验锁（`--user-run` · AGENTS §17）：判活被短路 ⇒ 用户正在体验也判 INACTIVE ──
  //   ★ 代表这一类错：`classifyLock` 永远把锁当 stale ⇒ `status` / `guard` 都放行，agent 照常
  //     构建 / 跑测 / kill，用户被再次打断 —— 正是 §17 要防的那件事，而且**没有任何症状**
  //     （`status` 也显示 INACTIVE，看起来像"用户没在跑"）。
  {
    file: 'tools/lib/experience.mjs',
    from: '  const byLock = classifyLock(read, { alive });',
    to: '  const byLock = classifyLock(read, { alive: () => false });',
    guard: 'tools/test/experience.test.mjs',
    what:
      '判活被短路（锁永远 stale）⇒ 用户正在体验时 `status` / `guard` 都报 INACTIVE ⇒ agent 再次打断用户' +
      '（`pid 活着 ⇒ active` 红）',
  },

  // ── 用户体验锁（`--user-run` · AGENTS §17）：win32 的命令行兜底不许把**扫描子进程自身**算命中 ──
  //   ★ 代表这一类错：`Get-CimInstance Win32_Process` 会列出 powershell 自己，而
  //     `-match '--user-run'` 这个字面量就在它自己的命令行里 ⇒ 不排除就必然自命中 ⇒
  //     用户退出游戏后 `status` 仍**恒报 ACTIVE**（且没有任何症状：看起来像"用户还在玩"）。
  {
    file: 'tools/lib/experience.mjs',
    from: '  if (Number.isInteger(spawnedPid) && spawnedPid > 0) selfPids.add(spawnedPid);',
    to: '  void spawnedPid; // 变异：selfPids 只含 process.pid（不排除扫描子进程自身）',
    guard: 'tools/test/experience.test.mjs',
    what:
      'win32 的命令行兜底不再把扫描子进程自己的 pid 加进 selfPids（selfPids 只含 process.pid）⇒ ' +
      '扫描必然自命中 ⇒ `tools/test/experience.test.mjs` 的「排除扫描子进程自身的 pid」用例红' +
      '（`status` 恒报 ACTIVE）',
  },

  // ── S0（插件运行时 v2）：`patch` 恢复的 **CAS**（缺陷 2）────────────────────────────────
  //   ★ 代表这一类错：恢复又退回"无条件写回 `pending.raw`"。窗口 = 写入覆盖值 → 下一条脚本指令派发，
  //     而那一整条指令里引擎自己 / 读点回调 / 另一条执行流都可能写同一个 dword ⇒ 无条件写回会把
  //     别人的写**静默抹掉**（文档的"净变化 0"只在这个窗口没人写过时才成立）。
  //   ★ 红点 = `instr-hook/patch-restore-cas` 三项正面撞它（地址值仍是别人的 / `restore_conflicts==1` /
  //     `restores==0`）；`patch-restore-clean` 是反向对照（正常恢复不许被 CAS 拒）。
  //   ★ 只为 `lift-instr-hook` 一个 target 重建（新加 CTest 条目时必填 `buildTarget`）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from: '    if (current == slot.written) {\n',
    to: '    if (true) {  // 变异：CAS 退化成无条件写回（别人的写被静默抹掉）\n',
    guard: 'ctest:instr-hook',
    ctest: 'instr-hook',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-instr-hook',
    what:
      '`patch` 的恢复退回**无条件写回** raw（CAS 判据失效）⇒ 窗口里别人写的同地址被静默抹掉；' +
      '`instr-hook/patch-restore-cas` 的地址值 / `restore_conflicts` / `restores` 三项红',
  },

  // ── S1a（quickts E1）：`JS_EVAL_FLAG_TYPESCRIPT` 真的被读 ──────────────────────────────
  //   ★ 代表这一类错：flag 加了但没人读（`s->ts = false`）⇒ 所有 `.ts` 仍在第一个类型注解处报错。
  //     这是**静默无效**型失败：`lift-qjs` 照常编过、`.js` 行为一字不变，只有 `.ts` 全炸。
  //   ★ 红点：`quickts/ts-hello` 求值失败 + `quickts/ts-examples-compile` 的 9/9 全红
  //     （`js-bytecode-identical` 仍绿 —— 那正是"只改 flags off"的对照面）。
  //   ★ 只为 `lift-quickts` 一个 target 重建；⚠ CTest 名 `quickts` ≠ target 名 `lift-quickts`。
  {
    file: 'apps/emulator-lift/third_party/quickjs-ng/quickjs.c',
    from: '    s->ts = (flags & JS_EVAL_FLAG_TYPESCRIPT) != 0;\n',
    to: '    s->ts = false;  // 变异：flag 加了但没人读（.ts 静默按 JS 解析）\n',
    guard: 'ctest:quickts',
    ctest: 'quickts',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-quickts',
    what:
      '`__JS_EvalInternal` 不读 `JS_EVAL_FLAG_TYPESCRIPT`（把 `s->ts` 钉成 false）⇒ `.ts` 全部在第一个' +
      '类型注解处报错；`quickts` 的 `ts-hello` / `ts-examples-compile` 当场红',
  },

  // ── S2a：指令点 → JS 的反向 sink（命中 id 的记录位置）──────────────────────────────────
  //   ★ 代表这一类错：把"记命中 id"写在**循环体尾部**（或 `if (!e.patch) continue;` 之后）。
  //     只读订阅（S2a 的全部订阅）没装 patch ⇒ 循环在 `continue` 走掉 ⇒ sink 永远收不到命中
  //     —— 症状是"`handle.onTick` 装了但永不跑"，没有报错、`stats().hits` 照样涨。
  //   ★ 红点 = `instr-hook/sink-hit-fields`（0 条 hit）；`plugin/point-hit` 也会红（同一机制）。
  //   ★ 只为 `lift-instr-hook` 一个 target 重建。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from:
      '        if (want_sink) {\n' +
      '            if (n_hits < 8) {\n' +
      '                hit_ids[n_hits++] = e.id;\n' +
      '            } else {\n' +
      '                hit_overflow.push_back(e.id);\n' +
      '            }\n' +
      '        }\n' +
      '        if (!e.cap_ints.empty() || !e.cap_ptrs.empty()) captureLocals(*cpu.mem, f, &e);\n' +
      '        if (!e.patch) continue;\n',
    to:
      '        if (!e.cap_ints.empty() || !e.cap_ptrs.empty()) captureLocals(*cpu.mem, f, &e);\n' +
      '        if (!e.patch) continue;\n' +
      '        if (want_sink) {  // 变异：记命中 id 挪到 `if (!e.patch) continue;` 之后\n' +
      '            if (n_hits < 8) {\n' +
      '                hit_ids[n_hits++] = e.id;\n' +
      '            } else {\n' +
      '                hit_overflow.push_back(e.id);\n' +
      '            }\n' +
      '        }\n',
    guard: 'ctest:instr-hook',
    ctest: 'instr-hook',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-instr-hook',
    what:
      '把"记命中 id"挪到 `if (!e.patch) continue;` **之后** ⇒ 只读订阅（没装 patch）在 continue 走掉、' +
      'sink 永远收不到命中；`instr-hook/sink-hit-fields`（0 条 hit）或 `plugin/point-hit` 红',
  },

  // ── S2a：每个 host→JS 入口都 drain（这里选 `runInstrHits`；S2c 起它取代 `runHookEntry`）──────
  //   ★ 代表这一类错：新入口（指令点 → JS）忘了 drain。QJS 的 job 队列是 per-runtime、没有
  //     "入口"概念 ⇒ 残留的 continuation 会落到**下一个入口**才跑（那里 `tick` / `ctx` 已经
  //     是另一个节点的），**没有任何症状**。
  //   ★ 红点 = `plugin/drain-per-entry` 的第二个方向（tick 里排的 microtask 必须在探针返回前
  //     打日志）；`plugin/point-hit` 不受影响（它的 tick 回调是同步的）。

  // ── S2a 复审 F9：`call()` 的 drain（`plugin/drain-per-entry` 的 ① 方向）──────────────
  //   ★ 之前只有 `runHookEntry` 的 drain 有常驻变异；`call()` 的 drain 只有报告里的一次性
  //     "修前红" ⇒ "删掉它会不会红"没有自检。这里补上（同一 buildTarget）。
  //   ★ 判据 = `plugin/drain-per-entry` 的 ①：start 里排的 continuation 必须在**start 的入口末尾**
  //     跑完 ⇒ 下一个读点的 onTrigger 读到的 `phase` 必须是 2；没 drain ⇒ 读到 1
  //     （`runHookEntry` / 泵都会在**更晚**才跑它，跨入口看不到）。

  // ── S2b：timeout 泵必须真的检查 once 的 deadline ────────────────────────────────────────
  //   ★ 代表这一类错：`pump()` 里把到期判定短路（`now >= deadline` 永远 false）⇒ **没有独立 timer**
  //     的承诺变成"永远不会超时"：插件 `await ctx.once(..., {timeoutMs})` 会永远挂着，Run 不收口、
  //     `--time-limit` 之前没有任何症状。
  //   ★ 红点 = `plugin/once-timeout`（不 fail、hook 表非空）。

  // ── S2b：Run 存活必须判 `hasPendingWork` ────────────────────────────────────────────────
  //   ★ 代表这一类错：`runClosed()` 退回"`runner.done()` 就收口" ⇒ `start` 返回 null 但 task 还在
  //     `await ctx.once(...)` 的 Run 会被当场收口（releaseRunHooks 撤掉 once 的临时 hook）⇒
  //     task 永远不 resume、promise 永挂，且**没有报错**。
  //   ★ 红点 = `plugin/task-keeps-run`（第一拍就 hook 表空 / readout 已经是 done）。

  // ── S2-3：`hasPendingWork` 的 `onces` 支（裸 ctx.once 是 Run 存活来源）──────────────────────
  //   ★ 代表这一类错：把 once 从存活来源里删掉 ⇒ `start` 只登记一条 `ctx.once`（不进 task）并
  //     返回 null 时，第一拍 `runClosed()` 就成立 ⇒ `releaseRunHooks` 撤掉 once 的临时 hook ⇒
  //     promise 永远 pending，而**没有任何症状**（旧复审 M1 就是删掉这支仍全绿）。
  //   ★ 红点 = `plugin/bare-once-keeps-run`（第一拍 hook 表就空 / readout 已是 done）。

  // ── S2c：`ctx.at` 的链必须由 `next()` 控制（不调 = 截断后续 at 参与者）────────────────────────
  //   ★ 代表这一类错：`truncated` 永远 false ⇒ 每个 at handler 之后都继续 ⇒ "不调 next 也能继续"。
  //     它的症状只有**顺序 / 条数**（`order`），`hits` 是匹配数、看不出来 ⇒ 红点在 order。
  //   ★ 红点 = `plugin/at-next-truncates`（截断那拍读到 order=[1,2]）。

  // ── S2c：`ctx.at` 订阅是 Run 存活来源（H-1）──────────────────────────────────────────────────
  //   ★ 代表这一类错：`hasPendingWork` 不算 at_subs ⇒ `start` 返回 null + 一条 at 的 Run
  //     第一拍就被收口（releaseRunHooks 撤掉订阅）⇒ 插件再也收不到命中，而且没有报错。
  //   ★ 红点 = `plugin/at-keeps-run`（第一拍 hook 表就空 / readout 已是 done）。

  // ── S2c：订阅被撤时 ui 侧的账必须跟着删（否则 handler 泄漏 / 还在跑）────────────────────────
  //   ★ 代表这一类错：`implOnInstrReleased` 只删 v1 handler / once，不删 `at_subs` ⇒
  //     `ctx.off(h)` 撤了 Entry 但 handler 还在 `at_subs`（僵尸账：`hasPendingWork` 永远真、
  //     Run 永不收口；若 handle 被复用还会跑到错的订阅上）。
  //   ★ 红点 = `plugin/at-off`（撤过之后再撤必须 false、后续派发只跑 h1）。

  // ── S2c：Tick 的代际（入口末尾 `ticks.clear()` ⇒ 跨入口 local.* 必须 stale）────────────────────
  //   ★ 代表这一类错：Tick 永不过期 ⇒ 存下来的旧 Tick 仍能读到**这一次入口**的 local 视图
  //     （在 S2c-2 的写面上这等于"改错一帧"）；`now` 快照本来就可以读，所以判据只能看 local。
  //   ★ 红点 = `plugin/tick-stale`（local.int 不抛 ⇒ staleOk=0）。

  // ── S2c-1 复审 F1（S2）+ S2c-2b：patch 写成功之后 ⛔ 不许 `break`（同点后面的订阅会被饿死）──
  //   ★ 代表这一类错：写完立刻 `break;` ⇒ 同一点后面的 `ctx.at` 既不 `hits += 1`、也进不了
  //     `hit_ids` ⇒ handler 静默不跑。
  //   ★ 红点 = `instr-hook/pending-same-addr`（同址两条 Sub 各写一次：guest 必须是后注册的 enc(9)；
  //     break 之后停在第一条的 enc(7) ⇒ 当场红）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from:
      '        (void)recordPending(e.id, addr, raw, written, &e);\n' +
      '    }\n',
    to:
      '        (void)recordPending(e.id, addr, raw, written, &e);\n' +
      '        break;  // 变异：写成功就 break（同点后面的订阅被饿死）\n' +
      '    }\n',
    guard: 'ctest:instr-hook',
    ctest: 'instr-hook',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-instr-hook',
    what:
      'patch 写成功后 `break;`（立刻跳出遍历）⇒ 同点后面的 Sub 既不 `hits += 1` 也进不了 sink；' +
      '`instr-hook/pending-same-addr` 红（guest 停在第一条的 enc(7)）',
  },

  // ── S2c-1 复审 F4（S3）：「Tick 的有效期**含本入口 drain**」的常驻变异 ─────────────────────────
  //   ★ 代表这一类错：`impl.ticks.clear();` 被挪到 drain **之前** ⇒ handler 里排的 continuation /
  //     once 的 `.then` 在 drain 里读 `tick.local.*` 就 stale（用户可见：读不到本拍 local，
  //     S2c-2 开写面后会变成"改错一帧"）。
  //   ★ 红点 = `plugin/tick-valid-during-drain`（`local.int(0)` 必须是 7 且不 stale）。

  // ── S2c-2：`{opcode}` 的闸门（`has_opcode_entry`）恒 false ⇒ 订阅永不匹配 ──────────────────────
  //   ★ 代表这一类错：`recomputeGates` 不再真维护（恒 false）⇒ `{opcode}` / `{script,opcode}`
  //     装上但永不命中，`hook.list().hits` 恒 0（没有任何报错）。
  //   ★ 红点 = `plugin/at-where-opcode`（首拍 `instrHits(all)` 必须是 1，修前 = 0）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from: '    st.has_opcode_entry = opcode;\n',
    to: '    st.has_opcode_entry = false;  // 变异：闸门恒 false（{opcode} 订阅永不匹配）\n',
    guard: 'ctest:plugin-runtime',
    ctest: 'plugin-runtime',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-runtime',
    what:
      '`recomputeGates` 把 `has_opcode_entry` 钉成 false（有 `{opcode}` 订阅也不读 pc）⇒ ' +
      '`{opcode}` / `{script,opcode}` 永不命中；`plugin/at-where-opcode` 红' +
      '（`instr-hook/add-ex-opcode` / `add-ex-opcode-gate` 连带红）',
  },

  // ── S2c-2：`{opcode}` 的闸门恒 true ⇒ 没有订阅也每拍多付一次 `rd32(pc)` ─────────────────────────
  //   ★ 代表这一类错：`if (st.has_opcode_entry)` 被短路成 `if (true)` ⇒ 全进程每一拍都读 pc
  //     （`{script,pos}` 这条最热的路径白付一次 guest 读，且没有任何症状）。
  //   ★ JS 面看不到这次读 ⇒ 红点在 C++ 的 `instr-hook/add-ex-opcode-gate`（`g_access` 正/负控制）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from: '    if (st.has_opcode_entry) f.opcode_ok = read32(*cpu.mem, f.pc, &f.opcode);\n',
    to: '    if (true) f.opcode_ok = read32(*cpu.mem, f.pc, &f.opcode);  // 变异：闸门恒 true（每拍都读 pc）\n',
    guard: 'ctest:instr-hook',
    ctest: 'instr-hook',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-instr-hook',
    what:
      '把 `{opcode}` 的读闸门短路成 `if (true)`（没有 `{opcode}` 订阅也每拍读 pc）⇒ ' +
      '`instr-hook/add-ex-opcode-gate` 的 `g_access.ea != kPcA` 负控制红（`add-ex-opcode` 连带红）',
  },

  // ── S2c-2（复审 F2）：`Tick` 的 `hits[0]` 必须判归属 ────────────────────────────────────────────
  //   ★ 代表这一类错：多 Impl 同活时 `makeTickObject` 仍用全局 `hits[0]` ⇒ 后注册实例的 `Tick.id`
  //     是**别人的**句柄（文档说"第一条订阅"，实际是"第一个注册者"；用户拿它 `off` 会撤错）。
  //   ★ 红点 = `plugin/at-tick-id-attribution`（B 实例的 `tick.id` 必须是 hB，修前 = hA）。

  // ── S2c-2b：多槽 pending 的恢复必须遍历**所有**槽 ───────────────────────────────────────────
  //   ★ 代表这一类错：`restorePendingLocked` 只结算第一槽（单槽思维）⇒ 同拍第二条订阅的覆盖
  //     永远留在 guest 里（净变化 ≠ 0），而 `restores` / `restore_conflicts` 都不算出错。
  //   ★ 红点 = `instr-hook/pending-multi-slot`（b 的地址在下一拍仍是 patch 值、b.restores = 0）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from: '    for (const PendingSlot& slot : slots) settleSlot(slot);\n',
    to: '    if (!slots.empty()) settleSlot(slots.front());  // 变异：只恢复第一槽\n',
    guard: 'ctest:instr-hook',
    ctest: 'instr-hook',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-instr-hook',
    what:
      '`restorePendingLocked` 只结算**第一槽**（多槽退回单槽思维）⇒ 同拍第二条订阅的覆盖留在 guest 里；' +
      '`instr-hook/pending-multi-slot` 红（`pending-slot-limit` / `pending-same-addr` 连带红）',
  },

  // ── S2c-2b：`tick.patch` 的写必须在 handler **之后** ──────────────────────────────────────────
  //   ★ 代表这一类错：在 `instrHookSetTickPatch` 里就把值写进 guest ⇒ handler 读到的是**打了补丁**
  //     的值（需求：patch 是"本条指令读之前"的覆盖，不是"handler 读之前"）。
  //   ★ 红点 = `plugin/tick-patch-cas` 的 `patchPreLocal`（handler 里 patch 之后必须读到 7，修前 = 5）。
  {
    file: 'apps/emulator-lift/src/runtime/instr_hook.cpp',
    from:
      '    e->tick_patch = true;\n' +
      '    e->tick_kind = kind;\n' +
      '    e->tick_index = index;\n' +
      '    e->tick_value = value;\n' +
      '    e->tick_addr = addr;\n',
    to:
      '    e->tick_patch = true;\n' +
      '    e->tick_kind = kind;\n' +
      '    e->tick_index = index;\n' +
      '    e->tick_value = value;\n' +
      '    e->tick_addr = addr;\n' +
      '    // 变异：在 handler 里就写（handler 会读到自己打的补丁）\n' +
      '    (void)write32(*st.probe_mem, addr, encodeInt(value, st.probe_frame->key));\n',
    guard: 'ctest:plugin-runtime',
    ctest: 'plugin-runtime',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-runtime',
    what:
      '`tick.patch` 在 handler 里**立刻**写（不等 `on_hits` 返回）⇒ handler 读到打了补丁的值；' +
      '`plugin/tick-patch-cas` 的 `patchPreLocal` 红（连带"该条指令读到 5"仍绿 ⇒ 红点可归因）',
  },

  // ── S2c-2b：Tick 写面的 stale 门必须在**任何写之前** ──────────────────────────────────────────
  //   ★ 代表这一类错：`tick.edit` 不查 `tickRefOf`（先写后查 / ★ 忘了查）⇒ 捕获的旧 Tick 跨入口
  //     仍能持久写 guest；`tick.local` 的 stale 仍会抛，所以只有写面露出这个洞。
  //   ★ 红点 = `plugin/tick-stale-write`（edit 不抛 + guest 目标槽被改）。

  // ── S2c-2 复审 F1：`where` 的键**存在但值是 null/undefined** 不能当"没给" ──────────────────────
  //   ★ 代表这一类错：`{script, pos: undefined}` 静默退化成 `{script}` 整本脚本订阅 —— 每拍命中、
  //     每拍一个 Tick（成本面最大的形态），而且**没有任何症状**（用户以为自己装的是单点）。
  //   ★ 红点 = `plugin/at-where-null-field`（6 条非法形态必须全抛；`hook.list()` 不许新增条目）。

  // ── S2c-2 复审 F2：`once` 的 Tick 调 `tick.patch` 必须回执 `once_tick` ──────────────────────────
  //   ★ 代表这一类错：不判 `TickRef::once`，落到 runtime 时 once 的临时条目已撤 ⇒ 回执
  //     `no_such_hook`（"句柄不存在"的误导读数；d.ts / 合同点名的是 `once_tick`）。
  //   ★ 红点 = `plugin/tick-patch-once-tick`（`code === "once_tick"` 的那一位）。

  // ── S3：独立全局 `log` 的**安装**（插件装载路径）──────────────────────────────────────────────
  //   ★ 代表这一类错：忘了在 `makeQuickJsPlugin` 装 `globalThis.log`（或把它挪进 `createImpl`，
  //     那样插件有、classic HUD 也有 —— 后半由 `ui-script-quickjs/sandbox` 的负控制抓）。
  //     插件里的 `log.info(...)` 会变成 ReferenceError / 静默没有输出，而且只在**用到**时才有症状。
  //   ★ 红点 = `plugin/global-log`（四路之一的 start 就抛 ⇒ Run failed；行数 / 级别也对不上）。

  // ── P0：`ctx.once` 必须接受 `ctx.at` 的全部 where 形态 ────────────────────────────────────────
  //   ★ 代表这一类错：`once` 回到"只认 {script,pos}"那一套 ⇒ `{script,lo,hi}` / `{script}` / `{opcode}`
  //     在注册时就 TypeError（save 翻页链 / "等下一拍"全部写不出来），而 `{script,pos}` 仍绿 ⇒
  //     单点用例看不出来。
  //   ★ 红点 = `plugin/once-where`（range / script / opcode 四个子用例的第一条就红）。

  // ── P0：`ctx.delay` 到期必须 resolve ────────────────────────────────────────────────────────
  //   ★ 代表这一类错：泵只摘账不 resolve ⇒ 那个 Promise 永远 pending、task 永远不 settle，Run 停在
  //     `run=waiting` 直到 `--time-limit`（**没有任何症状**）。
  //   ★ 红点 = `plugin/delay`（continuation 的 `delay: after` 永远不出现、readout 不是 done）。

  // ── P0：render 不得打开 Run 侧门（存下来的 RunCtx 仍 TypeError）──────────────────────────────
  //   ★ 代表这一类错：render 的 `RunEntryScope` 给 true ⇒ `in_run_entry` 在 render 里为真 ⇒
  //     `saved.fail/finish/quit/profile/at/delay` 全部被接受（成员表不是门面；render 能改 Run 终态）。
  //   ★ 红点 = `plugin/render-stored-runctx-rejected`（夹具的 `accepted:` 列表非空 ⇒ render false）。

  // ── B2′（2026-11-29）：导入直呼的 `idx` 错一位 ──────────────────────────────────────────────
  //   ★ 这一类错长什么样：发射器把 `PeImage::imports` 的下标写成 `idx + 1` ⇒ 生成物去直呼**下一个**
  //     导入的 shim（运行期 `byImportIndex(idx)` 拿到错的登记项）。后果是"调错 Win32 函数"，但在
  //     真实模块里往往**不立刻崩**（前几个导入都是 stdcall 0 参的时钟族）⇒ 只能靠形状 / 差分抓。
  //   ★ 红点 = `lift-shim-import` 的组 1：IR 文本断言 `i32 7` 不成立（并打出实际印出的 idx）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    // ★ A（2026-11-30）：`from` 必须带 `@lift_shim_import` 这个**唯一片段** —— 新机制加了
    //   同形的 `@lift_shim_reg(... i32c(import_index) ...)` 分支后，裸 `i32c(import_index)`
    //   在文件里出现 2 次；静态检查要求恰好 1 次（否则该变异只改新分支、旧守卫不红）。
    from: 'call i32 @lift_shim_import(i32 " + i32c(import_index)',
    to: 'call i32 @lift_shim_import(i32 " + i32c(import_index + 1u)',
    guard: 'ctest:lift-shim-import',
    ctest: 'lift-shim-import',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import',
    what:
      '发射器把 import_index 写成 index+1 ⇒ `lift-shim-import` 的 IR 文本断言红（直呼了错 shim）',
  },
  // ── A（2026-11-30）：寄存器直呼的 `idx` 错一位（与上一条同形的**新分支**变异）──────────────
  //   ★ 错长什么样：`@lift_shim_reg` 的 `import_index` 写成 `idx + 1` ⇒ 寄存器来源的直呼去
  //     调下一个导入的 shim。运行期闸门仍会兜住（`slot_ea` 对不上 / `regv` 对不上 ⇒ `lift_dyn`），
  //     但**形状**已经错了 ⇒ 只能靠 IR 文本抓。
  //   ★ 红点 = `lift-shim-import-reg/ir-hit`：断言 `call i32 @lift_shim_reg(i32 7, …)`。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: 'call i32 @lift_shim_reg(i32 " + i32c(import_index)',
    to: 'call i32 @lift_shim_reg(i32 " + i32c(import_index + 1u)',
    guard: 'ctest:lift-shim-import-reg',
    ctest: 'lift-shim-import-reg',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import-reg',
    what:
      '寄存器直呼把 import_index 写成 index+1 ⇒ lift-shim-import-reg/ir-hit 的 `i32 7` 文本断言红',
  },
  // ── M2′（2026-11-29）：trampoline 的 shim 快路径前提被短路 ────────────────────────────────────
  //   ★ 这一类错长什么样：`def->fast == ClockMs` 这个前提被删 ⇒ **任何**有实现的导入在派发循环里
  //     都被当成"无参 stdcall 时钟"执行（`take_control` / stdcall 1 参的 shim 会被错弹栈、副作用全丢）。
  //     真实模块里前几个导入恰好是时间族 ⇒ 不崩、只是静默错。
  //   ★ 红点 = `lift-shim-import` 的 M2′ 前提表（`fast != ClockMs` 的 def 必须返回 false）。
  {
    file: 'apps/emulator-lift/src/runtime/shim_clock_fast.h',
    from: 'def->fast == FastShim::ClockMs',
    to: 'true',
    guard: 'ctest:lift-shim-import',
    ctest: 'lift-shim-import',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import',
    what:
      'M2′ 的 `def->fast == ClockMs` 前提被短路（任何导入都被当成无参 stdcall 时钟）⇒ ' +
      '`lift-shim-import` 的 M2′ 前提表红（`fast == None` 的 def 也放行）',
  },
  // ── M2′（2026-11-29）：快路径的退栈字节写错 ──────────────────────────────────────────────────
  //   ★ 这一类错长什么样：`stdcall 0 参` 只该弹返回地址（`ESP += 4`），写成 `+= 8` 就多弹一个字：
  //     EAX 还是 `nowMs()`（看起来对），但返回后 guest 栈偏 4 字节 ⇒ 后续解析/返回全错、且**静默**。
  //   ★ 红点 = `lift-shim-import` 的 M2′ 差分（ESP 与老路不同）。
  {
    file: 'apps/emulator-lift/src/runtime/lift_abi.cpp',
    from: 'cpu.esp() += 4u;',
    to: 'cpu.esp() += 8u;',
    guard: 'ctest:lift-shim-import',
    ctest: 'lift-shim-import',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import',
    what:
      'M2′ 快路径把 stdcall 0 参的退栈写成 `ESP += 8`（多弹一个字）⇒ ' +
      '`lift-shim-import` 的 M2′ 差分红（ESP 与 `lift_shim_id` 不同）',
  },
  // ── M4（2026-11-30）：Peek 直呼**不取令牌** ────────────────────────────────────────────────────
  //   ★ 这一类错长什么样：`liftPeekShimFast` 直呼 `shimPeekMessageA`，但把 `GuestToken::Guard`
  //     那一步删掉 ⇒ 插件观察者（`onReadPoint`）可能在**共享容器外**跑，而 guest 可见状态一切照旧
  //     ⇒ 没有第二个症状。令牌是单例不变式，只能靠"观察者读 `heldByCurrentThread()`"抓。
  //   ★ 红点 = `lift-shim-import` 的 `peek/observer-token`（`obs.held` 为假 / violations 涨 1）。
  {
    file: 'apps/emulator-lift/src/runtime/lift_abi.cpp',
    from: 'GuestToken::Guard peek_token(guestToken());',
    to: '/* mutant: Peek 快路径的令牌那一步被去掉 */',
    guard: 'ctest:lift-shim-import',
    ctest: 'lift-shim-import',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import',
    what:
      'Peek 直呼不取 GuestToken（`peek_token` 那一步被删）⇒ `lift-shim-import` 的 peek/observer-token 红' +
      '（插件读点在共享容器外跑，且无其它症状）',
  },
  // ── A（2026-11-30）：寄存器 must 格的"写即清"被去掉 ─────────────────────────────────────────
  //   ★ 错长什么样：`mustClearReg` 不再清位（`xor ebx,ebx` 之后仍认为 ebx == 槽）⇒ `call ebx`
  //     仍被当成导入直呼。**运行期闸门会把它兜住**（regv=0 != slotv ⇒ 回退 `lift_dyn`）
  //     ⇒ 行为正确、只是没有收益，**任何差分 / 指纹都看不见**。
  //   ★ 红点只能是文本：`lift-shim-import-reg/ir-kill` 断言"该 EA 必须发 @lift_dyn"。
  {
    file: 'apps/emulator-lift/src/aot/lift_struct.cpp',
    from: '        mustClearIndex(g, s.index);',
    to: '        (void)g; /* mutant: 寄存器写不再清位 */',
    guard: 'ctest:lift-shim-import-reg',
    ctest: 'lift-shim-import-reg',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import-reg',
    what:
      'must 格不按隐式写清位（xor 不清 ebx）⇒ lift-shim-import-reg/ir-kill 红（`xor ebx,ebx` 之后仍直呼导入）',
  },
  // ── direct-clock（2026-11-30）：direct 的 `regv == slotv` 闸门被关掉 ─────────────────────────
  //   ★ 错长什么样：静态多认 / 槽漂移 / guest 不守 ABI 时，direct 仍执行 timeGetTime，
  //     而 A 路径会回退 `lift_dyn(regv)`。运行期**看得见**（clock_direct +1、EAX 变、fallback 不变），
  //     所以这条变异由 `direct-gate-mismatch` 点名红，不是只靠整体退出码。
  //   ★ 目标行 = direct 调用共用闸门时只给 direct 生效的 `kDirectRequireReg`；`lift_shim_reg`
  //     自己那次调用仍是 `/*require_reg=*/true`（A 的守卫不受影响，direct 的闸门单独失效）。
  {
    file: 'apps/emulator-lift/src/runtime/lift_abi.cpp',
    from: 'constexpr bool kDirectRequireReg = true;',
    to: 'constexpr bool kDirectRequireReg = false; /* mutant: direct 的 regv 闸门被关掉 */',
    guard: 'ctest:lift-shim-import-reg',
    ctest: 'lift-shim-import-reg',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import-reg',
    what:
      'direct ClockMs 的 regv 闸门被关掉（require_reg=false）⇒ ' +
      'lift-shim-import-reg/direct-gate-mismatch 红',
  },
  // ── shim 边界清理（2026-11-30）：`--max-frames` 的权威下沉到 DDraw Flip ──────────────────
  //   ★ 错长什么样：DDraw Flip 只在 `present()` 之后加帧数、**不比对** `cpu.shim.max_frames`
  //     ⇒ `--max-frames` 在 DDraw 呈现路径上永远到不了（修前就是这个形状，靠 AOT 主循环里
  //     每 shim 兜一次才没暴露；那层兜底已按设计删除）。
  //   ★ 变异 = 把 `>=` 反转成 `<`：第二帧（frameCount == max）不成立 ⇒ 守卫红。
  //     ⛔ 不用 `if (false)`：那会在 `/W4 /WX` 下变成构建失败（记成不可判定，等于没验）。
  //   ★ 判据 = `tests/ddraw.cpp` 的 `ddraw/max-frames-stop`（`!running` + `stop_why ==
  //     "max-frames"` + 帧数恰好到上限）。
  {
    file: 'apps/emulator-lift/src/runtime/ddraw_surface.cpp',
    from:
      '    if (cpu.shim.max_frames != 0 && m->presenter().frameCount() >= cpu.shim.max_frames) {\n',
    to:
      '    if (cpu.shim.max_frames != 0 && m->presenter().frameCount() < cpu.shim.max_frames) {  ' +
      '// 变异：比较方向反转 ⇒ 到期那一帧不置停\n',
    guard: 'ctest:ddraw',
    ctest: 'ddraw',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-ddraw',
    what:
      'DDraw Flip 的 max-frames 闸门比较方向反转 ⇒ ddraw/max-frames-stop 红' +
      '（`!running` / `stop_why` / 帧数三条断言）',
  },
  // ── shim 边界清理（2026-11-30）：`frame_watch` 漏掉 `frame_log_on` ──────────────────────
  //   ★ 错长什么样：`--frame-log` 被 CLI 接受，但帧体的门恒 false ⇒ **0 行 `[frame]`、无提示**。
  //     这正是设计 §2.2 / §4.3 要防的静默失效（默认档没有第二个观测点）。
  //   ★ 判据 = `tests/aot_token_summary.cpp` 新加的 `frame-log-lines`：`--frame-log --max-frames 2`
  //     的 `[frame]` 行数必须等于摘要的 `frames`（变异后 0 != 2）。⛔ 不依赖真游戏帧数（就是 2）。
  //   ★ 不用 `if (true)` 那种“帧体常开”：它会改变默认档的调用频率，却不是本守卫要抓的漏项
  //     （漏 `frame_log_on` 才是“接受了却不出行”）。
  {
    file: 'apps/emulator-lift/src/aot/aot_run.cpp',
    from:
      '        const bool frame_watch = frame_log_on || prof_.on || win_.on || frame_prof_.on ||\n' +
      '                                 memcpy_diag_on || lift::vfsTimingOn();\n',
    to:
      '        const bool frame_watch = prof_.on || win_.on || frame_prof_.on ||  // 变异：漏 frame_log_on\n' +
      '                                 memcpy_diag_on || lift::vfsTimingOn();\n',
    guard: 'ctest:aot-token-summary',
    ctest: 'aot-token-summary',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-token-summary',
    what:
      'frame_watch 漏掉 `frame_log_on` ⇒ `--frame-log` 被接受却 0 行 ⇒ ' +
      'aot-token-summary/frame-log-lines 红（行数 0 != frames 2）',
  },
  // ── Peek direct（2026-11-30）：发射器的 `peek_direct_imports` 站点选择被跳过 ──────────────
  //   ★ 错长什么样：所有**绝对槽**站点都发 `@lift_peek_direct`。运行期不会崩（`lift_peek_direct`
  //     的 `peekShimFastAllowed` 会因 `fast != PeekDirect` 返回 stub）⇒ **静默无收益**：
  //     任何差分 / 语义指纹都看不见。只有 IR 形状断言抓得住（与 A 的 `ir-kill` 同一条哲学）。
  //   ★ 判据 = `tests/lift_shim_import_reg.cpp` 的 `peek-direct-ir-hit`（期望恰好一条
  //     `@lift_peek_direct`；变异后该站点发 `@lift_shim_import` ⇒ 红）与 `peek-direct-ir-off`
  //     （清空集合后必须逐字节等于 B2′-only；变异后仍发 direct ⇒ 红）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '!reg_hit && structure_.peek_direct_imports.count(import_index) != 0',
    to:
      '!reg_hit /* 变异：Peek direct 的站点选择被跳过 ⇒ 所有绝对槽都发 @lift_peek_direct */',
    guard: 'ctest:lift-shim-import-reg',
    ctest: 'lift-shim-import-reg',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-shim-import-reg',
    what:
      'Peek direct 的站点选择被跳过（所有绝对槽都发 @lift_peek_direct）⇒ ' +
      'lift-shim-import-reg/peek-direct-ir-hit / -ir-off 红',
  },
  // ── GPR 回填活性过滤（2026-12-01 / REQ-01M8RBYJ8JS54DCEJHEKD0M6E9 阶段 1）：8/16 位 partial 写当整写 ──
  //   ★ 这一类错长什么样：`gprWriteDest` 把 8/16 位写（`mov al,1` / `mov ax,…`）当成"整 32 位覆写"
  //     ⇒ `gprRWOf` 的 `write` 含该槽、`read` 不含 ⇒ 目标块"先写后读"（其实旧值必须保留）被判成
  //     入口值死 ⇒ 前驱不再回填 EAX。目标块读到的高 24 位是**上上个块**的旧值。
  //   ★ 为什么运行期指纹抓不住：只在走过该路径、且目标块真的读旧高位时才分叉；冷路径整帧全绿。
  //     能红的只有 IR 形状：`lift-gpr-live-flush` 的 "B：partial 写（mov al,1）必须仍回填 EAX"。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from:
      '    } else if (spec.cls == lift::RegClass::Gpr8 || spec.cls == lift::RegClass::Gpr16) {\n' +
      '        rw->read = static_cast<std::uint8_t>(rw->read | (1u << spec.index));',
    to:
      '    } else if (spec.cls == lift::RegClass::Gpr8 || spec.cls == lift::RegClass::Gpr16) {\n' +
      '        rw->write = static_cast<std::uint8_t>(rw->write | (1u << spec.index));  // 变异：partial 写当整写',
    guard: 'ctest:lift-gpr-live-flush',
    ctest: 'lift-gpr-live-flush',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-live-flush',
    what:
      '把 `gprRWOf` 的 8/16 位 partial 写从"算 read（保留旧值）"改成"算整写" ⇒ ' +
      '`lift-gpr-live-flush` 当场红：**生成期硬检查先**点名 `edge 401000 -> 401100 slot=0 (eax)`' +
      '（B 用例的 `emitModule` 返回 false），断言的期望值不变（B：OFF={EAX} / ON={EAX}）。' +
      '同类错会让目标块读到旧的高 24 位，而运行期指纹只在冷路径分叉时才看得见',
  },
  // ── GPR 回填活性过滤（2026-12-01 · 复审 R1 修复）：入口判据退回 `all_entries`（漏 D21 case） ──
  //   ★ 这一类错长什么样：§4-2/§4-3 的入口判据（GPR deny + liveness seed）用 `all_entries`
  //     而不是**派发入口集**（`components` 的 `entries` 并集）。D21 跳表把某个已发射块首加进
  //     `comp.entries`（switch case）但故意不加进 `all_entries` ⇒ 该 case 的前驱回填被过滤，
  //     目标从 trampoline 直接进来时读到旧寄存器。真闭包上有 2 条这样的边（43AC00→43AC69、
  //     4D7871→4D7880）；能红的只有 IR 形状：`lift-gpr-live-flush` 的 H 用例。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from:
      '    std::set<std::uint32_t> gpr_entries = entry_set;\n' +
      '    for (const GenComponent& c : components) gpr_entries.insert(c.entries.begin(), c.entries.end());',
    to:
      '    std::set<std::uint32_t> gpr_entries = entry_set;  // 变异：GPR 入口判据退回 all_entries（漏 D21 case）',
    guard: 'ctest:lift-gpr-live-flush',
    ctest: 'lift-gpr-live-flush',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-live-flush',
    what:
      '把 GPR 回填的入口判据从**派发入口集**（含 D21 跳表 case）退回 `all_entries` ⇒ ' +
      '`lift-gpr-live-flush` 的 H 用例当场红：`H: ON={} != 期望 {EAX}`（D21 case 目标的前驱 ' +
      'EAX 回填被静默省掉）。F 用例覆盖不到这个分裂（那里 `entries == comp.entries`）',
  },

  // ── region 内 SSA 第一级（纯 load 侧，2026-12-01 · 父级裁决 ①/③）：多前驱被当单前驱 ──
  //   ★ 这一类错长什么样：`cacheFreeCore` 的目标前驱判据写成"Q 有前驱就行" ⇒ 多前驱 Q 也被 seed
  //     （只用**一条**前驱的值；另一条路径本来就该从 `%st` 读）。运行期只在走到另一条路径时错；
  //     能红的只有 IR 形状：`lift-gpr-ssa-edge` 的 #2（Q=0x401100 的 entry load 必须仍在）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from:
      '    if (it == preds_.end() || it->second.size() != 1) return false;\n' +
      '    if (*it->second.begin() != p) return false;',
    to: '    if (it == preds_.end()) return false;  // 变异：多前驱当单前驱',
    guard: 'ctest:lift-gpr-ssa-edge',
    ctest: 'lift-gpr-ssa-edge',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-ssa-edge',
    what:
      'region-SSA 的 seed 判据把 **多前驱 Q 当成单前驱**（只要 Q 有前驱就 seed）⇒ ' +
      '`lift-gpr-ssa-edge` 的 **#2 多前驱反例**当场红、**点名 bb_401100**：' +
      '`FAIL [#2 multi-pred] bb_401100 ON load 槽数 1 != 期望 2`' +
      '（OFF {EAX,ESP} / ON {ESP} —— 多前驱 Q 的 EAX entry load 被静默省掉，另一条路径会读到单一前驱的值）',
  },
  // ── region 内 SSA 第一级（2026-12-01）：入口块也 seed（漏 D21 / 派发入口 deny） ─────────
  //   ★ 这一类错长什么样：目标侧漏了 `gpr_entries_`（派发入口集，**含 D21 跳表 case**）⇒ case 目标
  //     被 seed；dispatcher 从 `%st` 直接进该块时读到的是前驱的值。能红的只有 IR 形状：
  //     `lift-gpr-ssa-edge` 的 #3（H 形状：`comp.entries` 含 Q、`emitModule` 的 entries 不含）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '    if (gpr_entries_.count(q) != 0) return false;',
    to:
      '    if (gpr_entries_.count(q) != 0 && false) return false;  // 变异：入口块也 seed（漏 D21）',
    guard: 'ctest:lift-gpr-ssa-edge',
    ctest: 'lift-gpr-ssa-edge',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-ssa-edge',
    what:
      'region-SSA 的 seed 判据漏掉**派发入口**（`gpr_entries_`，含 D21 跳表 case）⇒ ' +
      '`lift-gpr-ssa-edge` 的 **#3 entry/D21 反例**当场红：**生成期硬错**点名' +
      '`GPRSSA: bb_401100 has predecessor label \'entry\' …`（entry 块被 seed ⇒ §4.3 的 IR pred ' +
      '对账先抓住；#1/#3 两个 case 都红）。dispatcher 直接进来时会读到旧值',
  },

  // ── region B Phase 1（单前驱 store 删除，2026-12-02）：`free` 的 join 活性判据放宽 ────────────
  //   ★ 这一类错长什么样：`free` 的"目标是否需要这个值"（`live_true`，must 的 join 条件）被放宽成
  //     "一律不需要" ⇒ 多前驱 J 处的活性被无视，P 的 store 被删、J 的入口从 `%st` 读到旧值
  //     （或两臂各物化一次 = 1→2）。运行期只在走到 join 时错；能红的只有 IR 槽集合：
  //     `lift-gpr-ssa-join` 的 #10（`bb_409000` 的 EAX store 必须还在）。
  //   （任务的原始说法是"avail 的 join 取 ∩ 改 ∪"；本实现用 `free` 的 `live_true ∧ seedable`
  //     表达同一件事 ⇒ 放宽 `live_true` 那一半就是等价放宽。）
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '                        if ((tf.live_true & sbit) == 0) continue;  // 目标不需要它',
    to: '                        continue;  // 变异：不检查目标是否需要这个值（join 活性放宽）',
    guard: 'ctest:lift-gpr-ssa-join',
    ctest: 'lift-gpr-ssa-join',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-ssa-join',
    what:
      'region-B 的 `free` 判据把**多前驱 join 处的活性**放宽成"一律不需要"（去掉 `live_true` 检查）⇒ ' +
      '`lift-gpr-ssa-join` 的 **#10 菱形（值在 join 处活着）**当场红、点名 `bb_409000`：' +
      '`FAIL [#10 diamond-live] bb_409000 ON store 槽数 0 != 1`（P 的 EAX store 被删，' +
      '多前驱 J 的入口会从 `%st` 读到旧值；两臂各物化一次还会把 store 1→2）',
  },
  // ── region B Phase 1（2026-12-02）：`esc` 的块内观察点（obs_all）不按 ALL ───────────────────
  //   ★ 这一类错长什么样：`esc` 只按后继的**出口**观察点传播，漏了后继**块中途**的宿主调用 /
  //     停机（`syncBeforeHostCall` 读整份 `%st`）⇒ 上游 store 被删，宿主调用读到旧值（**静默**）。
  //     能红的只有 IR 槽集合：`lift-gpr-ssa-join` 的 #3（后继 `fsin`）与 #4（`stopped_mid`）。
  {
    file: 'apps/emulator-lift/src/aot/lift_gen_emit.cpp',
    from: '                    if (wf.obs_all) e = static_cast<std::uint8_t>(e | (0xFFu & ~wf.predef));',
    to: '                    // 变异：块内观察点不按 ALL（漏掉中途宿主调用/停机要看的旧值）',
    guard: 'ctest:lift-gpr-ssa-join',
    ctest: 'lift-gpr-ssa-join',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-gpr-ssa-join',
    what:
      'region-B 的 `esc` 漏掉后继**块内观察点**（`obs_all` / `predef`）的 ALL 义务 ⇒ ' +
      '`lift-gpr-ssa-join` 的 **#3 后继中途宿主调用**当场红、点名 `bb_403000`：' +
      '`FAIL [#3 mid-host-call] bb_403000 ON store 槽数 0 != 1`（P 的 EAX store 被删，' +
      '`fsin` 的 `syncBeforeHostCall` 读到旧值）；#4 `stopped_mid` 同样红',
  },

  // ── s7-contagion（2026-12-01 / `.tmp/aot-gpr-ssa/s7-poison/design.md` 的 `RELAX-SAFE`）─────────
  //   ★ 这一类错长什么样：开关**形参存在、判据失效** —— `if (!contagion_relax)` 写成 `if (true)`
  //     （闭包永远跑）。产物与今天逐字节相同（`--no-contagion-relax` 那一档"回退成功"照样绿），
  //     运行期语义也**不变**（判据只决定谁进 `structured` ⇒ 派发密度）⇒ 差分 / 五项指纹 / 端到端
  //     全绿；能红的只有 `lift-s7-contagion`：
  //       · 合成 `s7-contagion/on`：F（`0x91000000`）必须 structured + 到 H 的站点 host-call=1；
  //       · 真闭包 witness：`witness W(on)` 归零（OFF 档那 81 个"传染单元发出的宿主 call"站点消失）。
  {
    file: 'apps/emulator-lift/src/aot/lift_struct.cpp',
    from: '    if (!contagion_relax) {\n',
    to: '    if (true) {  // 变异：开关恒假 ⇒ 闭包永远跑（ON 档等于 OFF 档）\n',
    guard: 'ctest:lift-s7-contagion',
    ctest: 'lift-s7-contagion',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-s7-contagion',
    what:
      '把传染条款放宽的判据写死（`if (!contagion_relax)` → `if (true)`）⇒ 闭包永远跑、' +
      '`--s7-contagion-relax` 的 ON 档不再生效 ⇒ `lift-s7-contagion` 的 ' +
      '`s7-contagion/on`（合成单元 F=`0x91000000` 必须 structured + `call_sites_host==1`）当场红，' +
      '真闭包 witness 的 `W(on) > 0`（OFF 档传染单元 `4E7C41`/`4B77E0` 等发出的 81 个宿主 call 站点）' +
      '也归零；这条错只影响 `structured` 集合（运行期语义等价 ⇒ 差分 / 五项指纹全绿）',
  },
  // ── 消息泵 + UI 硬闸（`REQ-01M8VEKNFFZZVD3T683E6Z495D` 的可分离两块；2026-12-02）───────────
  //   ★ 四条各钉一类**静默**失效：
  //     ① UI 门的 fallback 从 LoudStop 放宽成 Allowed ⇒ 非 owner 线程照旧静默碰 wm / sink；
  //     ② Peek 泵之后不再观察 stop ⇒ 关窗永远没人看（run 会一直跑到别的原因）；
  //     ③ Peek 的泵退化成阻塞泵（wait_ms 0→5）⇒ 违反 Win32 Peek 非阻塞语义；
  //     ④ AOT 块边界重新长回宿主泵 ⇒ 关窗 / 输入上界静默退回"每 4096 条指令一次"。
  {
    file: 'apps/emulator-lift/src/runtime/host_thread_gate.h',
    from:
      '    hostGateLoudStop(cpu, api, kHostGateOffThreadWhy);\n' +
      '    return HostGateDecision::LoudStop;',
    to:
      '    // [变异] 非 owner 也放行（不再置停）\n' +
      '    return HostGateDecision::Allowed;',
    guard: 'ctest:winmm-host-ui-gate',
    ctest: 'winmm-host-ui-gate',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-host-ui-gate',
    what:
      'UI 硬闸对"非 owner、非 feeder"的宿主线程放行（fallback LoudStop→Allowed）⇒ Peek 直接碰 wm' +
      '（windowOffThread>=1）、MessageBoxA / SetCursorPos / _ShowDialog@12 都真去碰 sink ⇒ ' +
      '`winmm-host-ui-gate` 的 loud-stop / loud-stop-modal / loud-stop-cursor / loud-stop-dialog 同时红',
  },
  {
    file: 'apps/emulator-lift/src/shims/user32_window.cpp',
    from:
      '        // ★ 关窗 / ESC 的**观察点之一**：泵之后、返回之前（设计 §4.1 第 3 条）。\n' +
      '        noteHostStopIfRequested(cpu);\n',
    to:
      '        // [变异] 删掉 Peek 泵之后的宿主 stop 检查（关窗无人观察）\n',
    guard: 'ctest:message-pump',
    ctest: 'message-pump',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-message-pump',
    what:
      'Peek 的宿主泵之后不再调用 noteHostStopIfRequested（= 不再检查 stopRequested）⇒ 关窗/ESC 永远不会把 cpu.running 置 false ⇒ ' +
      '`message-pump-stop/stop-after-pump` 的 reason==Stopped / stop_why / running 断言红（改前是 UntilEa）',
  },
  {
    file: 'apps/emulator-lift/src/runtime/host_window.cpp',
    from: '        host_event_pump_(cpu, 0);',
    to: '        host_event_pump_(cpu, 5);  // [变异] Peek 的泵退化成阻塞泵',
    guard: 'ctest:message-pump',
    ctest: 'message-pump',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-message-pump',
    what:
      'Peek 的宿主泵拿到 wait_ms=5 ⇒ 每次空队列 Peek 最多阻塞 5 ms（违反 Win32 Peek 非阻塞 / 设计 v2 §4.1）⇒ ' +
      '`message-pump-stop/peek-nonblocking` 的 wait_ms==0 断言红',
  },
  {
    file: 'apps/emulator-lift/src/aot/aot_run.cpp',
    from: '        cpu_.eip = ea;',
    to:
      '        presenter_.pumpHostEvents();  // [变异] 块边界重新泵宿主事件\n' +
      '        cpu_.eip = ea;',
    guard: 'tools/test/aot-boundary-shape.test.mjs',
    what:
      'AOT 块边界重新调用 presenter_.pumpHostEvents() ⇒ 宿主事件又由块边界驱动（关窗 / 输入上界退回每 4096 条）⇒ ' +
      '`aot-boundary-shape/no-host-semantics` 的禁用词扫描红（只扫代码 token，注释不算）',
  },
  // ── winmm 定时器服务（设计 v2 §1.3 / §1.4 / §7.2 的 P1；2026-12-03）────────────────────────
  //   ★ 三条各钉一类**静默**失效（服务在 P1 没有产品调用者，所以判据全在 `winmm_timer.cpp` /
  //     `winmm_stop_bound.cpp` 的具名断言上）：
  //     ① `TIME_KILL_SYNCHRONOUS` 的等待被删 ⇒ kill 早于回调返回（事件顺序红）；
  //     ② kill 的上界退化成"立即到期" ⇒ `kill-timeout` 的**耗时下界**红（12 / 计数仍会过 ⇒
  //        只断"返回 12"是不够的，这条变异正是那条下界的理由）；
  //     ③ `stop()` 的有界等待改成无界 ⇒ 子进程挂住、看门狗 5 s 后以 7 退出 ⇒ 父进程的
  //        `==6` 断言红（⛔ 不是让 CTest 等到超时 —— 那会被记成"不可判定"）。
  {
    file: 'apps/emulator-lift/src/runtime/winmm_timers.cpp',
    from: '    return waitRunningCallbackLocked(lock, id);',
    to: '    return kMmsyserrNoError;  // [变异] 删掉 TIME_KILL_SYNCHRONOUS 的等待（kill 立即返回）',
    guard: 'ctest:winmm-timer-service',
    ctest: 'winmm-timer-service',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-timer-service',
    what:
      '`TIME_KILL_SYNCHRONOUS(0x100)` 的 kill 不再等回调返回（直接返回 0）⇒ ' +
      '`winmm-timer-service/kill-synchronous` 的 `!returned_early` 与事件顺序 ' +
      '`enter → exit → kill-return` 同时红（kill 早于回调返回）',
  },
  {
    file: 'apps/emulator-lift/src/runtime/winmm_timers.cpp',
    from:
      '    const auto deadline =\n' +
      '        std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.kill_wait_ms);',
    to: '    const auto deadline = std::chrono::steady_clock::now();  // [变异] 上界 = 0（不等回调）',
    guard: 'ctest:winmm-timer-service',
    ctest: 'winmm-timer-service',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-timer-service',
    what:
      'kill 的等待上界退化成 0（等价 `wait_for(0)`）⇒ 阻塞的回调还没返回就超时 ⇒ ' +
      '`winmm-timer-service/kill-timeout` 的 `elapsed_ms >= kill_wait_ms/2` 下界红' +
      '（返回 12 / `killTimeouts()==1` 仍会过 ⇒ 这条变异证明"真的等满了上界"）',
  },
  {
    file: 'apps/emulator-lift/src/runtime/winmm_timers.cpp',
    from:
      '    if (!cv_.wait_for(lock, std::chrono::milliseconds(bound_ms),\n' +
      '                      [this] { return thread_done_; })) {\n' +
      '        printStopTimeoutDiagLocked(bound_ms);\n' +
      '        std::_Exit(6);  // 设计 §1.6：6 = winmm 停机超时\n' +
      '    }',
    to:
      '    (void)bound_ms;  // [变异] 无界等待：删掉 stop() 的 join 上界\n' +
      '    cv_.wait(lock, [this] { return thread_done_; });',
    guard: 'ctest:winmm-stop-bound',
    ctest: 'winmm-stop-bound',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-stop-bound',
    what:
      '`stop()` 的有界等待改成无界 ⇒ 回调永久的子进程挂死；子进程的测试侧看门狗 5 s 后 ' +
      '`std::_Exit(7)` ⇒ `winmm-stop-bound` 父进程的"子进程退出码 == 6"断言红（拿到 7）',
  },
  // ── winmm P4 · C-1：`timeSetEvent` 接服务（设计 v2 §1.4；2026-12-03）─────────────────────────
  //   ★ 代表"服务分叉没生效"这一类错：AOT 的 `cpu_.winmm` 已接服务，若分叉条件失效，
  //     `timeSetEvent` 会落到 `cpu.winmm == nullptr` 的**响亮停**（非 AOT 路径已于 2026-12-03
  //     删除，没有旧 vector 可回退）⇒ `winmm-timer-service/route-shim` 子进程当场中止。
  //   ★ 判据在路由用例上：服务 id / `svc.started()` 必须被观察到；短路后连观察点都到不了。
  {
    file: 'apps/emulator-lift/src/shims/kernel32_time.cpp',
    from:
      '    if (cpu.winmm != nullptr) {\n' +
      '        // ---- P4 服务分支（AOT 产品臂）----\n' +
      '        // ★ trace 互斥（防御）',
    to:
      '    if (false && cpu.winmm != nullptr) {  // [变异] service 分叉短路\n' +
      '        // ---- P4 服务分支（AOT 产品臂）----\n' +
      '        // ★ trace 互斥（防御）',
    guard: 'ctest:winmm-timer-service',
    ctest: 'winmm-timer-service',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-timer-service',
    what:
      '`timeSetEvent` 的服务分叉条件被短路（`cpu.winmm != nullptr` 恒假）⇒ 落到"没有 ' +
      'WinmmTimerService"的 `shimAbort`，`winmm-timer-service/route-shim` 子进程中止（CTest 非 0）；' +
      '服务 id / `svc.started()` 都不可能被观察到',
  },
  // ── winmm P4 · C-2：一次性 `winmm :` 摘要行的门（设计 §1.7；2026-12-03）────────────────────
  //   ★ 代表"摘要读数越过 `everStarted()/failed/start_refused` 门"这一类错：`winmm :` 行若在
  //     `--max-frames 1` 的 boot（不 arm 定时器、没有服务线程）也出现，摘要就在**没有发生**的
  //     情况下报告了一张全零的服务读数，还会把 `aot-token-summary` 的"缺省 info 档没有 winmm 行"
  //     变成假绿。默认档由 `detail` 门挡住，本变异只打掉"本轮 arm 过 / 失败 / 被拒"这层门。
  {
    file: 'apps/emulator-lift/src/aot/aot_host.cpp',
    from:
      '            if (winmm_ever_started || winmm_.failedFast() || winmm_start_refusals != 0) {',
    to:
      '            if (winmm_ever_started || winmm_.failedFast() || winmm_start_refusals != 0 || true) {  ' +
      '// [变异] `winmm :` 行失去"本轮 arm 过"门（始终打）',
    guard: 'ctest:aot-token-summary',
    ctest: 'aot-token-summary',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-aot-token-summary',
    what:
      '一次性 `winmm :` 行失去"`everStarted()` / failed / start_refused"门 ⇒ 不 arm 定时器的 ' +
      '`--max-frames 1` run 也打这张全零服务读数 ⇒ `aot-token-summary/default-gated` 的 ' +
      '"没有 `winmm :` 行"断言红',
  },
  // ── winmm P2：`Clock` seqlock 快照（设计 v2 §2.7；2026-12-03）──────────────────────────────
  //   ★ 代表"暂停区间没被结算"这一类错：`unfreeze()` 不把 `paused_100ns_` 加上本次冻结区间
  //     ⇒ 冻结看起来生效、但解冻后 guest 时间**向前跳**了一整段暂停（存档时间戳 / 控制层 sample
  //     都不对）。它是**静默**的：不崩、不报错，只是读数错。
  //   ★ 守卫 `apps/emulator-lift/tests/clock_snapshot.cpp`（CTest `clock-snapshot`；pure / 顶层注册）。
  {
    file: 'apps/emulator-lift/src/runtime/clock.h',
    from:
      '        paused_100ns_.store(paused_100ns_.load(std::memory_order_relaxed) + elapsed,\n' +
      '                            std::memory_order_relaxed);',
    to:
      '        // [变异] 不再累加暂停区间（解冻后 now100ns / pausedCommittedMs 不扣暂停）\n' +
      '        (void)elapsed;',
    guard: 'ctest:clock-snapshot',
    ctest: 'clock-snapshot',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-clock-snapshot',
    what:
      '`unfreeze()` 不再把本次冻结区间累加进 `paused_100ns_` ⇒ `clock-snapshot/unfreeze-deducts-pause` 的 ' +
      '`now100ns == 1.5s` / `pausedCommittedMs == 300` 两条当场红（解冻后时间把整段暂停算进去，' +
      '且 committed 仍是 0）；`frozen-does-not-advance` 不受影响（它只读冻结中的一致快照）',
  },
  // ── winmm P2：`GuestLayout` 三页（设计 v2 §1.2 #5 / §7.2 的 `winmm-layout`；2026-12-03）───────
  //   ★ 代表"新栈压到既有区间上"这一类错：winmm 的 1 MiB 栈一挪进主栈，两条执行流会互相踩栈
  //     （P3 真跑回调时才炸，P2 的布局守卫是唯一能提前抓住它的地方）。
  //   ★ 变异形态选"把 `winmm_stack_top` 挪进主栈 [0x0002F000,0x00130000)"，⛔ 不改断言强度：
  //     `region-layout/winmm-disjoint` 会点名"winmm-stack ∩ stack"。
  {
    file: 'apps/emulator-lift/src/runtime/image.h',
    from: '    std::uint32_t winmm_stack_top = 0x007F0000u;',
    to: '    std::uint32_t winmm_stack_top = 0x00120000u;  // 变异：落进主栈 [0x0002F000,0x00130000)',
    guard: 'ctest:region-layout',
    ctest: 'region-layout',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-region-layout',
    what:
      '`winmm_stack_top` 从 0x007F0000 改成 0x00120000（栈 = [0x00020000,0x00120000)）⇒ 与主栈 ' +
      '[0x0002F000,0x00130000) 重叠 ⇒ `region-layout/winmm-disjoint` 红（点名 winmm-stack ∩ stack），' +
      '`region-layout/shape` 与 `-pairwise-disjoint` 不受影响之外的两条新用例 ' +
      '`-winmm-stack-gap` 也会红（间隔变 0）',
  },
  // ── winmm P3 C-1：第二 guest 上下文的 TEB（设计 v2 §1.2 #5 / §2.5；2026-12-03）──────────────
  //   ★ 代表"第二上下文没换 TEB"这一类错：`winmm_cpu_ = source` 之后忘记把 `fs_base` 指到
  //     winmm 自己的 TEB（或谁把这一行改回 `source.fs_base`）⇒ 回调的 `fs:[0]` / TLS 数组仍是
  //     主线程那一份（真机上就是 BUG-22 的串线形态）。它是**静默**的：能跑、能返回，只是状态写错线程。
  //   ★ 判据不止 `fs_base`：`winmm-second-context/prepare` 还断言 TEB+0x24 == winmm id、
  //     +0x2C == winmm TLS 数组、worker 的 `GetCurrentThreadId` == winmm id。
  {
    file: 'apps/emulator-lift/src/runtime/winmm_context.cpp',
    from: '    winmm_cpu_.fs_base = winmm_teb_;',
    to: '    winmm_cpu_.fs_base = source.fs_base;  // [变异] 第二上下文继续用主线程的 TEB',
    guard: 'ctest:winmm-second-context',
    ctest: 'winmm-second-context',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-second-context',
    what:
      '`WinmmContext::prepare` 的 `fs_base` 改回 `source.fs_base`（主 TEB）⇒ ' +
      '`winmm-second-context/prepare` 的 `ctx.fsBase() == winmm_teb` 与 worker 的 `out.fs_base` 两条红；' +
      '`TlsSetValue` 因为 `fs_base` 指向主 TEB 而写进**主线程**的 TLS 数组 ⇒ ' +
      '`winmm_tls_array+4 == 0xDEADBEEF` / 主 `tls_array_ea+4 == 0` / 主 `TlsGetValue(1) == 0` 三条也红' +
      '（实测 155 checks / 5 failures）',
  },
  // ── winmm P3 C-2：第二上下文的 SEH 归属（设计 v2 §1.2 #6 / §2.5 / §7.2；2026-12-03）──────────
  //   ★ 代表"SEH 串回主线程状态机"这一类错：`sehOf(cpu)` 忽略 `cpu.seh` ⇒ 第二上下文的
  //     `RaiseException` 被主 `Seh` 吃掉（真机上就是回调的展开帧交给另一条线程的状态机）。
  //     它是**静默**的：两边都不崩，只是计数 / handler 派发落在错误的上下文里。
  {
    file: 'apps/emulator-lift/src/runtime/x86.h',
    from: '    if (cpu.seh != nullptr) return *cpu.seh;',
    to: '    if (false && cpu.seh != nullptr) return *cpu.seh;  // [变异] 跳过第二上下文的 Seh',
    guard: 'ctest:seh-second-context',
    ctest: 'seh-second-context',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-seh-second-context',
    what:
      '`sehOf(cpu)` 不再优先 `cpu.seh`（回到永远 `host->seh()`）⇒ winmm 的 `RaiseException` 落到主 `Seh`：' +
      '`seh-second-context/prepare` 的 `&sehOf(ctx.cpu()) == &ctx.seh()` 红；`raise` 的 ' +
      '`ctx.seh().raiseCount() == 1` 变 0、`m.seh().raiseCount() == 0` 变 1、`step()` 不再返回 ' +
      '`CallHandler`（winmm 的 Seh 是空的）⇒ 多条红',
  },
  // ── winmm P3 C-2：跨宿主线程的 guest CS 真阻塞（设计 v2 §2.4 / §7.2；2026-12-03）────────────
  //   ★ P3-9：变异**不能**选"给 winmm 用主 thread_id" —— 宿主 `recursive_mutex` 按宿主线程归属，
  //     同一 guest id 仍会阻塞 ⇒ 那条不会让"阻塞"断言红。能红的是"不阻塞"：把 `blocking`
  //     分支退化成 `try_lock`（拿不到立即 false）⇒ worker 在主线程 Leave 之前就返回 false。
  {
    file: 'apps/emulator-lift/src/shims/kernel32_sync.cpp',
    from:
      '        GuestToken::YieldGuard yield(guestToken());\n' + '        m->lock();',
    to:
      '        GuestToken::YieldGuard yield(guestToken());\n' +
      '        if (!m->try_lock()) return false;  // [变异] blocking 分支退化成 TryEnter',
    guard: 'ctest:winmm-cs-block',
    ctest: 'winmm-cs-block',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-cs-block',
    what:
      '`CriticalSectionTable::enter` 的 `blocking` 分支从 `m->lock()`（真阻塞）退化成 `try_lock` ⇒ ' +
      '主线程持锁时 worker 的 `Enter` 立即返回 false（不再阻塞）⇒ `winmm-cs-block` 的 ' +
      '`returned_while_held` / `entered == false` 与 `worker_enter_ok` 当场红',
  },
  // ── winmm P3 C-3：C2 guest 原子硬闸（设计 v2 §1.7；2026-12-03）────────────────────────────
  //   ★ 代表"闸对主线程也开火 / 主线程语义被改变"这一类错 —— 这是本阶段最想防的失效形状：
  //     加了闸却忘了豁免主线程，于是 `lock` 前缀一出现就把**正常的主线程执行**停掉。
  //     它**不是**静默的（会响亮停），但它会伪造出"原子闸在工作"的绿：winmm 用例仍然停，
  //     只是主线程正向对照也停了 —— 只有"返回 true 且五个读数不变"的断言会红。
  //   ★ 判据 = `guestAtomicGate` 的第一行；改成只豁免 `audio_feeder`。
  {
    file: 'apps/emulator-lift/src/runtime/guest_atomic.h',
    from: '    if (cpu.guest_thread_is_main || cpu.audio_feeder) return true;',
    to: '    if (cpu.audio_feeder) return true;  // [变异] 删掉主线程判据',
    guard: 'ctest:winmm-no-atomic',
    ctest: 'winmm-no-atomic',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-winmm-no-atomic',
    what:
      '`guestAtomicGate` 删掉 `guest_thread_is_main` 判据（只留 `audio_feeder`）⇒ 主线程也响亮停：' +
      '`winmm-no-atomic/gate` 的"主线程返回 true / 五个读数逐位不变"四条红；' +
      '`interlocked-increment` 的主线程返回 1 / 内存变 1 / `running` 三条红；' +
      '`lock-xadd` 的正向对照（`UntilEa` / data==1 / eax==0）三条红',
  },
  // ── 3D P0（2026-12-03 / REQ-01M8X2N220R6649N6H801J0120）：`TestCooperativeLevel` 又"答丢设备"──
  //   ★ 代表这一类错：`+0x0C TestCooperativeLevel` 不再无条件 `S_OK`（例如"补个真机形状"：
  //     丢焦点 / 没有 Present 过就答 `D3DERR_DEVICELOST`）。它是**静默**的：guest 的 Reset 协议
  //     `0x498930` / `0x498720` 一读到 `88760868h` 就进 `Sleep(100) → 重试 ≤0x32` 的循环，而本线
  //     `present` 恒 `S_OK`（没有真丢 / 恢复路径）⇒ 那个循环**永远不会自愈**，只会在宿主里空转；
  //     而 HRESULT 只有那一个调用点看得见（没有画面 / 指纹症状）。
  //   ★ 判据 = 本单新用例 `d3d9/device-lost-minimal` 的第一条断言（0x0C ⇒ `D3D_OK`）。
  {
    file: 'apps/emulator-lift/src/shims/d3d9.cpp',
    from:
      '    //   guest 的 `DEVICELOST → Sleep(100) → 重试` 循环因此永远不会发生（`3d-gap.md` §6 #8）。\n' +
      '    call.result = d3d9::kOk;',
    to:
      '    //   guest 的 `DEVICELOST → Sleep(100) → 重试` 循环因此永远不会发生（`3d-gap.md` §6 #8）。\n' +
      '    call.result = 0x88760868u;  // 变异：D3DERR_DEVICELOST（本线没有该状态机）',
    guard: 'ctest:d3d9',
    ctest: 'd3d9',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9',
    what:
      '`TestCooperativeLevel` 不再恒 S_OK（改成 D3DERR_DEVICELOST）⇒ `d3d9/device-lost-minimal` 的' +
      '第一条断言（0x0C ⇒ D3D_OK）当场红；这条错是静默的（guest 会进一个本线永远不会自愈的' +
      ' DEVICELOST 重试循环，而 HRESULT 只有那一个调用点看得见）',
  },
  // ── 3D P3（2026-12-03 / REQ-01M8X2N2PJ5W8AD4Y4N1HCNBV1）：CreateRenderTarget 不标 standalone ──
  //   ★ 代表这一类错：`+0x70 CreateRenderTarget` **建出来了**、也写了 `ppSurface`，但表面没有
  //     `TextureInfo::standalone` 标记 ⇒ `setRenderTarget` 的 ownerless 判据（纹理表面 ∧ owner==0）
  //     把它拒成 `D3DERR_INVALIDCALL`。它是**静默**的：F1 截图整条链（`0x4B4C5F` ← `sub_4B4B90`）
  //     只在错误串里写一句"レンダリングターゲットサーフェイス作…"，画面上什么都没有；而 `CreateRenderTarget`
  //     本身返回 `S_OK` ⇒ 只看返回值发现不了。离屏 plain surface 的拒绝面（`d3d9p/set-render-target-offscreen-refused`）
  //     与本条正交：那边必须继续是 false。
  //   ★ 判据 = `d3d9/create-render-target` 的 `SetRenderTarget(0, out) ⇒ S_OK` 那一条（随后
  //     Clear/GetRenderTargetData/LockRect 的像素断言都不会跑到）。
  {
    file: 'apps/emulator-lift/src/shims/d3d9.cpp',
    from: '                                 d3d9::kPoolDefault, &why, &out_of_memory, /*standalone=*/true);',
    to: '                                 d3d9::kPoolDefault, &why, &out_of_memory, /*standalone=*/false);',
    guard: 'ctest:d3d9',
    ctest: 'd3d9',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-d3d9',
    what:
      '`CreateRenderTarget` 建出的 surface 不标 standalone（owner==0 的纹理表面）⇒ `d3d9/create-render-target` ' +
      '的 `SetRenderTarget(0,out) ⇒ S_OK` 当场红（`D3DERR_INVALIDCALL`）；CreateRenderTarget 本身仍答 S_OK，' +
      '所以这是"看返回值发现不了"的静默绑不上',
  },
  // ── 插件 module 求值预算（2026-12-03 / REQ-01M8S9QVBJMZKH91JCPTYWWWJN）──────────────
  //   ★ 代表这一类错：module 窗口**照抄回调预算**（`kCallbackOpLimit` = 100k ≈ 2 ms）。
  //     它是**静默**的：顶层死循环那条仍然会红（反正都会被打断），但"正常建表"的插件在装载期
  //     被误杀 ⇒ 用户看到的是"这个插件装不上"，而不是"预算设错了"。
  //   ★ 判据 = `plugin/module-load-big-table`（20 万条纯 JS 建表必须成功）；死循环那条
  //     `plugin/module-load-budget` 不区分 2 ms 与 2 s，所以红点必须在 big-table。
  {
    file: 'apps/emulator-lift/src/ui/script_quickjs.cpp',
    from: 'constexpr std::uint32_t kModuleLoadOpLimit = 100\'000\'000u;',
    to: 'constexpr std::uint32_t kModuleLoadOpLimit = lift::plugin::kCallbackOpLimit;  // 变异：module 复用回调档',
    guard: 'ctest:plugin-runtime',
    ctest: 'plugin-runtime',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-runtime',
    what:
      'module 求值的 op_limit 退回回调档（100k ≈ 2 ms）⇒ 正常的顶层建表被误杀；' +
      '只有 `plugin/module-load-big-table` 红（死循环那条在 100k 档也会被打断 ⇒ 不区分两档）',
  },
  // ── 插件设置：读点又嵌了一份字面缺省（REQ-01M8S98VP1CK29T9GTG56X5EWY；2026-12-03）──────────
  //   ★ 代表这一类错：读点不经过 `settingDefault(SETTINGS_SPEC, key, …)`，又手抄一份
  //     `boolSetting(ctx, domain, "on", false)` ⇒ schema 的 `entries[k].default` 与代码 fallback
  //     回到**两份真源**。它是**静默**的：页面按 schema 显示 10、插件按字面量 5 跑，没有日志、
  //     没有报错；今天两者恰好相等 ⇒ 没有任何运行时症状。
  //   ★ 判据 = `field-switch/static-contract` 的 `boolSetting(ctx, domain, "on", false` 禁令
  //     （带前缀，修好的 `settingDefault(SETTINGS_SPEC, "on", false)` 不会被误判）。
  {
    file: 'apps/emulator-lift/scripts/plugins/field-point-visible.ts',
    from: '        on: boolSetting(ctx, domain, "on", settingDefault(SETTINGS_SPEC, "on", false), { domainId: CONFIG_DOMAIN }),\n',
    to: '        on: boolSetting(ctx, domain, "on", false, { domainId: CONFIG_DOMAIN }),\n',
    guard: 'ctest:plugin-field-switch',
    ctest: 'plugin-field-switch',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-field-switch',
    what:
      '`settingsFor` 的 `on` 读点又嵌了一份字面缺省（去掉 `settingDefault`）⇒ schema default 与代码 fallback ' +
      '回到两份真源（页面 10 / 插件 5，静默）⇒ `field-switch/static-contract` 的带前缀禁令当场红',
  },
  // ── 随包插件清单（C1b，2026-12-03 / REQ-01M8S9QVY22RKC7A1XG9GBW7TZ）──────────────
  //   ★ 代表这一类错：`plugins.disabled` **不再生效**（稀疏禁用表被无视）⇒ 玩家在配置界面关掉的
  //     随包插件照装。它是**静默**的：能启动、能跑，只是"我明明关了它"。
  //   ★ 判据 = `plugin-index/enabled/...` 的"禁一项 ⇒ 只剩 alpha"；全启用 / 未知 id 不受影响。
  {
    file: 'apps/emulator-lift/src/plugin/plugin_index.cpp',
    from: '        excluded.push_back(id);',
    to: '        // [变异] 无视 disabled：不把禁用 id 加进排除表\n        (void)id;',
    guard: 'ctest:plugin-index',
    ctest: 'plugin-index',
    buildDir: 'apps/emulator-lift/out',
    buildTarget: 'lift-plugin-index',
    what:
      '`enabledBundledEntries` 不再把 `plugins.disabled` 命中的 id 加进排除表（无视禁用）⇒ ' +
      '`plugin-index` 的"稀疏禁用：禁 beta ⇒ 只剩 alpha"当场红（实际仍是 alpha,beta）',
  },
];

let mutationRunSeq = 0;

/**
 * 跑**一条**变异：预检基线 → 施加（journal）→ 跑守卫（CTest 带单测超时）→ **无论成败都还原 +
 * 全文比对** → 判四态。
 *
 * ★ 为什么抽成导出函数：`tools/test/mutate-timeout.test.mjs` 要用**假守卫命令**验
 *   "超时 ⇒ 不可判定（超时）+ 继续下一条 + 还原仍执行"，而真 CTest 要构建 C++（慢且本机可能没有构建目录）。
 *   注入点全在 `ctx`（`root` / `runCtest` / `rebuild` / `verifyCtest` / `journalPath` / `logDir` /
 *   `ctestTimeoutSec`），缺省就是真实实现 —— 主流程与工具行为不因可测试性而分叉。
 *
 * 四态（⛔ 不许混）：
 *   - 红：`ok:true`（守卫退出码非 0 = 抓住了变异）；
 *   - 绿：`ok:false`（守卫退出码 0 = 没抓住）；
 *   - 不可判定(超时)：`unverifiable:true, unverifiableKind:'timeout'`（**不是**红）；
 *   - 不可判定(其它)：`unverifiableKind:'other'`（构建失败 / 构建目录未配置 / node 守卫 skip）。
 *
 * @returns {Promise<{result:object|null, restoreProblem:string|null}>} `result:null` ⇒ 还原失败（调用方必须中止）
 *   ★ async：`runCtest` / `verifyCtest` 走 `runCtestOnce` → `runTimedCommand`，那条路必须让事件循环转。
 */
export async function runMutationEntry(m, ctx = {}) {
  const root = ctx.root ?? ROOT;
  const runCtest = ctx.runCtest ?? runCtestGuard;
  const rebuild =
    ctx.rebuild ?? ((dir) => buildCtestTargets(null, dir, { target: buildTarget }));
  const verifyCtest =
    ctx.verifyCtest ?? ((name, buildDir, opts) => runCtestOnce(name, null, buildDir, opts));
  const journalPath = ctx.journalPath ?? null;
  const journalEntries = ctx.journalEntries ?? [];
  const buildDir = m.buildDir ?? CTEST_BUILD_DIR;
  const timeoutSec = ctx.ctestTimeoutSec ?? m.ctestTimeoutSec ?? null;
  // ★ `buildTarget`（条目字段）⇒ 三次构建都只重建守卫生效的那个 target：
  //   基线 / 变异 / 还原各一次，全量重链 15 MB 的 exe 是这条自检**唯一的**大头。
  //   ⛔ 安全性由「一轮结束的全量重建」兜底（`finalizeBuildDirs`）—— 这里省掉的只是**这一轮的**
  //   "顺便把无关 exe 重链两遍"，不是"基线的正确性"。
  const buildTarget = m.buildTarget ?? null;
  const ctestOpts = { root, timeoutSec, buildTarget };
  const abs = path.join(root, m.file);
  const before = fs.readFileSync(abs, 'utf8');
  if (!before.includes(m.from)) {
    // ★ 这不是"守卫没抓住"，而是**清单过期**：`from` 已经不在源文件里 ⇒ 这次自检什么也没验到。
    return {
      result: { ...m, verdict: '⚠ 变异点没找到（源文件已变 ⇒ 清单过期）', ok: false, stale: true },
      restoreProblem: null,
    };
  }
  // ★ CTest 条目在**施加变异之前**先验基线：构建目录没配置 / 用例不存在 / 基线本来就红 / **超时** /
  //   **基线被 skip** ⇒ 这次变异什么都证明不了 ⇒ 记"无法判定"，⛔ 不记成"守卫没红"、更不记成"守卫红了"。
  if (m.ctest) {
    // ★ 基线这一跑也要留日志：`-V` 下的 `***Skipped` 是**唯一**能认出"基线根本没跑"的证据
    //   （基线被 skip ⇒ 变异那一跑同样会 skip ⇒ 本批什么都证明不了）。
    const preLogDir = ctx.logDir ?? path.join(root, '.tmp', 'mutate-check', 'logs');
    fs.mkdirSync(preLogDir, { recursive: true });
    const preLog = path.join(preLogDir, `base-${process.pid}-${++mutationRunSeq}.log`);
    let pre;
    let preLogText = '';
    const preFd = fs.openSync(preLog, 'w');
    try {
      pre = await runCtest(m.ctest, preFd, buildDir, ctestOpts);
    } finally {
      fs.closeSync(preFd);
    }
    try {
      preLogText = fs.readFileSync(preLog, 'utf8');
    } catch {
      preLogText = '';
    }
    fs.rmSync(preLog, { force: true });
    const preSkipped = !pre.unavailable && ctestSkippedFromLog(preLogText, pre.status ?? null);
    if (pre.unavailable || preSkipped || pre.status !== 0) {
      const why = pre.unavailable ?? (preSkipped ? `\`${m.ctest}\` 基线被 skip（SKIP_RETURN_CODE 77）` : `\`${m.ctest}\` 基线退出码 ${pre.status}`);
      return {
        result: {
          ...m,
          verdict: `⏭ **无法判定（${pre.timedOut ? '超时' : '其它'}）**（CTest 基线${preSkipped ? '被 skip' : '不成立'}：${why}）`,
          ok: false,
          unverifiable: true,
          unverifiableKind: pre.timedOut ? 'timeout' : 'other',
          ran: { skipReason: why },
        },
        restoreProblem: null,
      };
    }
  }
  // ★ **先写 journal 再动文件**（原子：临时文件 + rename）。这一条就是"崩溃安全"的全部：
  //   进程在下一行之后被 SIGKILL / 断电打断时，下一次启动能从 journal 里认出"盘上是变异文"
  //   并把原文写回去，而不是把变异态当成正常起点继续跑。
  const mutated = before.replace(m.from, m.to);
  const entry = { file: m.file, before, mutated, guard: m.guard };
  if (m.ctest) {
    // CTest 类条目：恢复源文件 ≠ 恢复 exe ⇒ 把重建所需的信息也记下来
    entry.ctest = m.ctest;
    entry.buildDir = buildDir;
  }
  if (journalPath) journalAdd(journalPath, journalEntries, entry);
  fs.writeFileSync(abs, mutated);
  let code = null;
  let ran = null; // {pass, fail, skipped, skipReason}
  let unavailable = null; // CTest 条目：构建/ctest 跑不起来
  let timedOut = false; // 其中"跑不起来"恰好是**超时**（四态里的第三态，⛔ 与"其它"分开）
  let ctestSkipped = false; // CTest 条目：守卫**被 skip**（SKIP_RETURN_CODE 77）⇒ 不可判定(其它)
  let restoreProblem = null;
  // ★ 子进程输出落 `.tmp/`（gitignored）—— ⛔ 不写系统临时目录：沙箱里那可能是唯一写不进去的地方
  const LOG_DIR = ctx.logDir ?? path.join(root, '.tmp', 'mutate-check', 'logs');
  fs.mkdirSync(LOG_DIR, { recursive: true });
  const log = path.join(LOG_DIR, `mutate-${process.pid}-${++mutationRunSeq}.log`);
  try {
    // ★ 沙箱里不能**捕获**子进程输出（管道要命名管道 ⇒ EPERM）⇒ 用**文件描述符重定向**拿同一份答案
    //   （`tools/corpus.mjs` 的 `runCapture()` 就是这么绕的）。为什么要这份输出：
    //   **守卫 skip 时退出码也是 0** —— 只看退出码会把"这台机器上没跑"误报成"守卫没红"（实测踩过：
    //   `emulator-numeric-ops` 的两条要 `dist/install`，本机没有 ⇒ 变异看起来"没抓住"，其实是没跑）。
    const fd = fs.openSync(log, 'w');
    try {
      if (m.ctest) {
        const r = await runCtest(m.ctest, fd, buildDir, ctestOpts);
        code = r.status ?? null;
        unavailable = r.unavailable ?? null;
        timedOut = Boolean(r.timedOut);
        // ★ **在 `finally` 删日志之前**读：`-V` 下的 `***Skipped` 是 skip 的唯一证据（ctest 退出码仍 0）。
        //   ⛔ 只看退出码会把 skip 记成「❌ 守卫没红」—— 那是假红，会让整档自检坏掉。
        if (!unavailable && !timedOut) ctestSkipped = ctestSkippedFromLog(fs.readFileSync(log, 'utf8'), code);
      } else {
        const r = spawnSync(process.execPath, ['--test', '--test-isolation=none', m.guard], {
          cwd: root,
          stdio: ['ignore', fd, fd],
        });
        code = r.status;
      }
    } finally {
      fs.closeSync(fd);
    }
    if (!m.ctest) {
      const text = fs.readFileSync(log, 'utf8');
      const num = (k) => Number(new RegExp(`^ℹ ${k} (\\d+)$`, 'm').exec(text)?.[1] ?? 0);
      const skipReason = /^﹣ .*?# (.+)$/m.exec(text)?.[1] ?? null;
      ran = { pass: num('pass'), fail: num('fail'), skipped: num('skipped'), skipReason };
    }
  } finally {
    fs.rmSync(log, { force: true });
    // ★ 无论成败（**含超时**）都还原；还原后**比对全文**（只比长度不够）
    fs.writeFileSync(abs, before);
    if (m.ctest) {
      // ★ 还原只还原了**源文件**；判据在 exe 里 ⇒ 必须重建回基线，否则下一次 ctest 会假红。
      //   顺手把「还原 ⇒ 再跑必须绿」也机械化：不绿 / 超时未结束就中止（退出码 2）。
      const build = rebuild(buildDir);
      if (build.error || build.status !== 0) {
        restoreProblem = '还原后重建失败（exe 仍是变异版）';
      } else {
        const run = await verifyCtest(m.ctest, buildDir, ctestOpts);
        if (run.timedOut) {
          restoreProblem = `还原后 \`${m.ctest}\` 超时未结束（基线判不了）`;
        } else if (run.unavailable || run.status !== 0) {
          restoreProblem = `还原后 \`${m.ctest}\` 仍红（基线没有恢复）${run.unavailable ? `：${run.unavailable}` : ''}`;
        }
      }
    }
  }
  if (restoreProblem) return { result: null, restoreProblem };
  if (fs.readFileSync(abs, 'utf8') !== before) {
    return { result: null, restoreProblem: `${m.file} 与施加前不一致` };
  }
  // ★ 只有"还原 + 全文比对通过"之后才把条目移出 journal（顺序反了就等于"以为还原了"）
  if (journalPath) journalDrop(journalPath, journalEntries, entry);
  if (m.ctest) {
    return {
      result: {
        ...m,
        code,
        ran: ctestSkipped
          ? { skipReason: '守卫被 skip（SKIP_RETURN_CODE 77：这台机器没有 GPU / 输入不在场）' }
          : unavailable
            ? { skipReason: unavailable }
            : null,
        // ★ 三支（与 node 分支 `:2876-2884` 对齐）：红 / 绿 / **无法判定(其它：守卫被 skip)**。
        //   ⛔ skip 不许记成「❌ 守卫没红」（假红）—— 也不许记成「✅ 守卫红了」（假绿）。
        verdict: unavailable
          ? timedOut
            ? `⏭ **无法判定（超时）**（${unavailable}）`
            : `⏭ **无法判定（其它）**（${unavailable}）`
          : ctestSkipped
            ? '⏭ **无法判定（其它）**（守卫 skip：SKIP_RETURN_CODE 77 ⇒ 这台机器没有 GPU / 输入不在场）'
            : code !== 0
              ? `✅ 守卫红了（CTest 退出码 ${code}）`
              : '❌ **守卫没红**（CTest 退出码 0）',
        // ★ 与 node 侧一致：**跑不起来 / 没跑（skip）≠ 守卫没抓住**。`unavailable`（构建目录缺失 /
        //   cmake 不可用 / 构建失败 / 超时）只是"这台机器上无法判定"，⛔ 不许记成 `failed` 并 exit 1 ——
        //   否则在没有 `apps/emulator-cxx/out` 的机器上，所有 CTest 条目都会被误报成"守卫坏了"。
        ok: !unavailable && !ctestSkipped && code !== 0,
        unverifiable: Boolean(unavailable || ctestSkipped),
        unverifiableKind: unavailable ? (timedOut ? 'timeout' : 'other') : ctestSkipped ? 'other' : null,
      },
      restoreProblem: null,
    };
  }
  const skipped = ran && ran.fail === 0 && ran.skipped > 0;
  return {
    result: {
      ...m,
      code,
      ran,
      verdict: code !== 0
        ? `✅ 守卫红了（退出码 ${code}）`
        : skipped
          ? `⏭ **无法判定（其它）**（守卫 skip，退出码 0）：${ran.skipReason ?? '（无原因）'}`
          : `❌ **守卫没红**（退出码 0${ran ? `，跑了 ${ran.pass} 条` : ''}）`,
      ok: code !== 0,
      unverifiable: Boolean(skipped),
      unverifiableKind: skipped ? 'other' : null,
    },
    restoreProblem: null,
  };
}

/**
 * @returns {Promise<number>} 退出码：0 = 全部按预期变红；1 = 有守卫没抓住破坏 / 清单过期；
 *   2 = 还原失败 / **内部错误**（已中止；工作树可能被污染）；3 = 启动自愈拒绝运行（journal 非法 /
 *   工作树内容与 journal 不符）；4 = **全部条目都无法判定（其它原因）**（本机没有可跑的守卫 ⇒ 不能算通过）；
 *   5 = **有 CTest 守卫超时**（不可判定(超时) ⇒ 不能算通过；⛔ 不许被 exit 0 掩盖）
 *   ★ async：`runMutationEntry` → `runCtestOnce` → `runTimedCommand` 的等待循环必须让事件循环转。
 */
export async function main(argv = process.argv.slice(2)) {
  // ★ `--match <子串>`：只跑匹配的变异（匹配 `file` / `what` / `guard`）。
  //   ★ 为什么必须有：本工具**会临时改写工作树里的文件** ⇒ 只想验"我这一域新加的守卫会不会红"时，
  //     不该被迫把全部变异跑一遍（窗口越长，越可能撞上别的进程在编辑）。技能文档里写的
  //     `pnpm tools mutate check --match shape` 原先**只是个不存在的 flag**（被静默忽略 ⇒ 跑全套）。
  const mi = argv.indexOf('--match');
  const match = mi >= 0 ? (argv[mi + 1] ?? null) : null;
  // ★ `--ctest-timeout <秒>`：全局覆盖 CTest 单测超时（缺省按守卫名分层，见 `CTEST_TIMEOUT_SEC`）。
  //   放在 `--help` 之前解析：错误的开关必须立刻红，而不是跑完全套才知道。
  const cti = argv.indexOf('--ctest-timeout');
  let ctestTimeoutSec = null;
  if (cti >= 0) {
    const raw = argv[cti + 1];
    const sec = Number(raw);
    if (raw === undefined || !Number.isFinite(sec) || sec <= 0) {
      console.error(`--ctest-timeout 只认正数秒（给的是 ${JSON.stringify(raw)}）`);
      return 1;
    }
    ctestTimeoutSec = sec;
  }
  // ★ `--tier <all|active|frozen|lift|js>`：全量 504 条里约一半是**冻结件**（`apps/emulator-new`
  //   与已废弃的 `apps/emulator`），跑它们只证明"冻结件没被改"；日常用 active / lift / js 分档，
  //   全量留给收口。缺省 all（不改变原有语义）。
  const ti = argv.indexOf('--tier');
  const tier = ti >= 0 ? (argv[ti + 1] ?? '') : 'all';
  if (!['all', 'active', 'frozen', 'lift', 'js'].includes(tier)) {
    console.error(`--tier 只认 all / active / frozen / lift / js（给的是 ${JSON.stringify(tier)}）`);
    return 1;
  }
  const isFrozen = (m) => m.file.startsWith('apps/emulator-new/') || m.file.startsWith('apps/emulator/');
  let selected = match ? MUTATIONS.filter((m) => `${m.file} ${m.what} ${m.guard}`.includes(match)) : MUTATIONS;
  if (tier === 'active') selected = selected.filter((m) => !isFrozen(m));
  else if (tier === 'frozen') selected = selected.filter(isFrozen);
  else if (tier === 'lift') selected = selected.filter((m) => m.file.startsWith('apps/emulator-lift/'));
  else if (tier === 'js') selected = selected.filter((m) => !m.guard.startsWith('ctest:'));
  // ★ `--help` 必须**只打用法就走**：它原先落到"跑全套变异"那条路（实测踩过一次）——
  //   而本工具**会临时改写工作树里的文件**，在有别的进程（人或 agent）正在编辑时跑，
  //   还原那一步可能把别人的改动一起写回去。
  if (argv.includes('--help') || argv.includes('-h')) {
    console.log(
      '用法：node tools/mutate-check.mjs [--list] [--match <子串>] [--tier all|active|frozen|lift|js]\n' +
        '                              [--ctest-timeout <秒>]\n\n' +
        '  不带参数 = 逐条施加变异 ⇒ 跑对应守卫 ⇒ 要求退出码非 0（最后逐条还原并比对全文）。\n' +
        '  --tier active 跳过冻结件（emulator-new / 已废弃 emulator）；lift 只跑 emulator-lift；js 跳过 CTest。\n' +
        '  --ctest-timeout <秒> 覆盖 CTest 守卫的**单测超时**。缺省按守卫名分层：\n' +
        '    普通 120 s；名字里含**独立段** `assets` / `external`（如 assets-gpu / external-boot）600 s。\n' +
        '    超时 ⇒ 收掉 ctest 与被守可执行组成的**进程树**、记「不可判定（超时）」并继续下一条；\n' +
        '    ⛔ 超时**不是**「守卫红了」。四态：红 / 绿 / 不可判定(超时) / 不可判定(其它)。\n' +
        '  ★ 条目可带 `optInEnv`（如 `LIFT_STRESS`）：那指向**配置期 opt-in** 的 CTest（注册落在\n' +
        '    `if(... AND DEFINED ENV{…})` 里）⇒ 没设该 env 时记「不可判定（本机未启用）」并打\n' +
        '    `⏭ 本机未启用`，⛔ 与「⛔ 守卫不存在」（注册被删，必须响）分开。要看它：设好 env ⇒\n' +
        '    重新 configure + 构建，再跑本工具。\n' +
        '  ⛔ **它会临时改写工作树里的文件** ⇒ 有别的进程正在编辑本仓时**不要**跑（还原会覆盖别人的改动）。\n' +
        '  --list 只列清单（不动任何变异文件；但每次启动都会先自愈上次中断留下的 journal）。\n' +
        '    ★ 它同时做**静态存在性检查**（`file` 在不在、`from` 还是不是源文件的子串、\n' +
        '      `buildTarget` 是否等于 `CMakeLists.txt` 里 `add_test(NAME … COMMAND …)` 推出的可执行 target；\n' +
        '      不构建、不施加变异）\n' +
        '      ⇒ 清单过期（源文件改名 / 搬家 / 文案改写）或 target 名填错在这里就非 0 退出，\n' +
        '        而不是等全量跑到那一条（填错的 target 会让那条变异永远记「不可判定（构建失败）」）。\n' +
        '  --match <子串> 只跑 file / what / guard 里含该子串的变异（例：--match shape）。\n' +
        `  ★ **日常只跑你这轮动到的那一条**（\`--match <该条 what 里的独特子串>\`）。不带 \`--match\` = **全量 ${MUTATIONS.length} 条**，\n` +
        `    其中 ${MUTATIONS.filter((m) => m.ctest).length} 条是 CTest 条目、每条要 **2 次增量构建**（变异前 / 还原后各一次）+ **3 次 ctest**\n` +
        '    （基线 / 变异 / 还原确认）⇒ 代价随条数线性放大，**十几分钟起步**；而且它会**临时改写工作树里的文件**\n' +
        '    ⇒ 别人还在编辑、或正在测墙钟 A/B 时 ⛔ 不要开。\n' +
        '    全量是**刻意扫**（改过清单结构 / 里程碑前），⛔ 不是"顺手跑一下"。\n\n' +
        '  退出码：0 全部按预期变红 / 1 有守卫没抓住或清单过期 / 2 还原失败 / 内部错误 / 3 启动自愈拒绝运行 /\n' +
        '          4 全部不可判定(其它) / 5 有不可判定(超时)。\n\n' +
        '  崩溃安全：动文件前把 {file,before,mutated,guard?} 原子写进 .tmp/mutate-check/journal.json；\n' +
        '  SIGINT/SIGTERM 同步恢复；SIGKILL/断电后下次启动自己恢复。判不了（盘上是第三种内容）⇒\n' +
        '  拒绝运行、退出码 3、journal 保留。',
    );
    return 0;
  }
  // ★ 启动自愈（--list 也做）：上次若是被 SIGKILL / 休眠 / 断电打断，工作树里可能还留着变异态。
  //   ⛔ 不先处理就继续跑 = 可能"在变异态上跑绿"；判不了就拒绝运行（一个字节也不写）。
  const journalPath = resolveJournalPath(ROOT);
  const recovery = recoverMutationJournal({ root: ROOT, journalPath });
  if (!recovery.ok) {
    console.error(
      `✗ 拒绝运行：启动自愈未完成（${recovery.reason}）。journal 保留在 ${journalPath}。\n` +
        '  修法：人工确认那些文件当前内容后，把 journal 里的 before/mutated 改对（或确认工作树已是原文再删掉 journal）后重试。',
    );
    return 3;
  }
  // ★ `--match` 一条都没选中时**两条路都必须报**（`--list` 与 check）：否则 `--list --match 打错的串`
  //   会打"0 条里验证了 0 条 / 静态检查通过"—— 一次**空验证**看起来像通过（正是本条要防的假绿）。
  if (match && selected.length === 0) {
    console.error(`没有匹配「${match}」的变异（--list 看清单）`);
    return 1;
  }
  if (argv.includes('--list')) {
    const gone = [];
    for (const m of selected) {
      const missing = guardMissing(m);
      // ★ `⛔ 守卫不存在` 是**统一的可 grep 标记**：`--list` 与 check 两条路都必须打它。
      //   原先这里只打 `⛔ ${missing}`（例如"⛔ 守卫文件不存在：…"）⇒ 同一件事有两种字面，
      //   守卫（`tools/test/mutate-journal.test.mjs` 的新用例）只能各配一个断言。
      // ★ 第三种状态（`{unverifiable}`：本机没启用的**配置期 opt-in** 守卫）单独打 `⏭ 本机未启用`：
      //   它既不是"⛔ 守卫不存在"（注册被删 ⇒ 必须响），也不是"跑了没红"。⛔ 不许混进前两类。
      const goneWhy = typeof missing === 'string' ? missing : null;
      const offWhy = missing !== null && typeof missing === 'object' ? missing.unverifiable : null;
      console.log(
        `${m.what}\n    ${m.file}  ⇒ 守卫 ${m.guard}` +
          (goneWhy ? `\n    ⛔ 守卫不存在 —— ${goneWhy}` : '') +
          (offWhy ? `\n    ⏭ 本机未启用 —— ${offWhy}` : ''),
      );
      if (goneWhy) gone.push({ m, missing: goneWhy });
    }
    if (gone.length) {
      console.error(
        `\n⛔ ${gone.length}/${selected.length} 条**指向不存在的守卫**（跑起来会让"守卫红了"变成假绿）：\n` +
          gone.map(({ m, missing }) => `  - ${m.file}（${missing}）`).join('\n'),
      );
    }
    // ★ 静态存在性检查（**只读**：不构建、不施加变异）：`file` 在不在、`from` 还是不是它的子串、
    //   以及带 `buildTarget` 的条目与 CMakeLists 的 `add_test(NAME … COMMAND …)` 映射一致。
    //   原先这一步只在"全量跑到那一条"时才发生（`⚠ 变异点没找到`）⇒ 清单可以静默过期一整轮，
    //   而 `--list` 看起来一切正常。现在 `--list` 一次就把全部失配报出来（判据见 `staticManifestCheck`）。
    const stat = staticManifestCheck(selected, ROOT);
    for (const s of stat.skipped) console.log(`    ⏭ 静态检查跳过：${s.file}（${s.why}）`);
    if (stat.problems.length) {
      console.error(
        `\n⛔ ${stat.problems.length}/${selected.length} 条**静态失配**` +
          '（`from` 已不是源文件的子串 / 出现次数 ≠ 1 / `buildTarget` ≠ `add_test(NAME … COMMAND …)` 推出的 target / ' +
          'spawn 产品 exe 但缺 `add_dependencies`：' +
          '全量跑到它只会记「变异点没找到」/「不可判定（构建失败）」或**静默只改第一处**，什么也没验到）：',
      );
      // ★ 逐条：`⛔ <file>: from 片段已不存在` + 从 `what` 取的一句话（定位用）
      for (const p of stat.problems) console.error(`  ⛔ ${p.file}: ${p.why}\n      ${p.what}`);
    }
    if (gone.length || stat.problems.length) return 1;
    console.log(
      `\n静态检查通过：${selected.length} 条里验证了 ${stat.checked} 条` +
        `（file 存在 + from 是源文件子串且**恰好出现 1 次**）` +
        (stat.targetChecked ? ` · buildTarget：${stat.targetChecked} 条与 CMakeLists 的 add_test 映射一致` : '') +
        (stat.spawnChecked + stat.spawnNotApplicable
          ? ` · spawn 产品 exe：${stat.spawnChecked} 条 add_dependencies 覆盖` +
            `（${stat.spawnNotApplicable} 条不 spawn 其它 target，判据不适用）`
          : '') +
        (stat.skipped.length ? ` · ${stat.skipped.length} 条不适用（多文件声明，已逐条报出）` : ' · 0 条不适用'),
    );
    return 0;
  }

  // ★ 用户体验锁（`--user-run`）**不挡变异自检**（用户口径 2026-11-27：体验构建永远走 `out-user/`，
  //   本工具在 `out/` 里改文件 / 构建不会影响体验）。锁只用于**杀进程前认人**：
  //   `node tools/experience.mjs status`（AGENTS §17）。⛔ 不要在这里加"让路"阻塞。

  const results = [];
  // ★ 信号恢复要看的"当前已施加"清单 + journal 里的条目（两者同源，顺序一致）
  const journalEntries = [];
  // ★ 一轮结束的**全量重建回基线**（每个构建目录一次，⛔ 不带 `--target`）。
  //   为什么：条目带 `buildTarget` 时本轮只重建守卫那一个 target ⇒ `out/` 里其它 exe 可能停在
  //   **变异版**。谁拿它去测墙钟 A/B 就是静默错（没有症状）⇒ 收尾必须回到基线，失败就不许 exit 0。
  //   ⛔ 唯一不走这条的是"还原失败"（源文件可能还是变异文 ⇒ 全量构建会把变异编进去）——
  //     那条路保留 journal，由下次启动的 `recoverMutationJournal`（它自己全量重建）自愈。
  const buildDirs = [...new Set(selected.filter((m) => m.ctest).map((m) => m.buildDir ?? CTEST_BUILD_DIR))];
  const finish = (code) => {
    if (!buildDirs.length) return code;
    const fin = finalizeBuildDirs(null, buildDirs);
    if (!fin.ok) {
      console.error(
        `\n✗ **exe 未能重建回基线**（${fin.failedDir}：${fin.why}）⇒ 不能算通过：` +
          `\`${fin.failedDir}\` 里可能有停在变异版的 exe（⛔ 别拿它测 A/B）。`,
      );
      return 2;
    }
    console.log(`已全量重建回基线（${fin.dirs.length} 个构建目录，全量 target、不带 --target）`);
    return code;
  };
  installSignalGuards(journalPath);
  for (const m of selected) {
    // ★ 守卫不存在 ⇒ 这次变异**什么也证明不了**（`node --test <缺失文件>` 退出码 1 会被读成"守卫红了"）
    const gone = guardMissing(m);
    if (gone && typeof gone === 'string') {
      results.push({ ...m, verdict: `⛔ **守卫不存在**（${gone}）⇒ 本次变异什么也没证明`, ok: false, guardGone: true, missingWhy: gone });
      continue;
    }
    if (gone) {
      // ★ **配置期 opt-in 的守卫没启用** ⇒ 本机跑不了它。记「无法判定（其它）」，⛔ 不是"守卫没红"
      //   （更不是"红了"）：`runCtestOnce` 对未注册的用例只能拿到 `No tests were found` + 退出码 0。
      results.push({
        ...m,
        code: null,
        ran: { skipReason: gone.unverifiable },
        verdict: `⏭ **无法判定（其它）**（${gone.unverifiable}）`,
        ok: false,
        unverifiable: true,
        unverifiableKind: 'other',
      });
      continue;
    }
    // ★ 施加 → 跑守卫 → 还原 → 判四态，全在 `runMutationEntry` 里（导出给超时守卫用同一份实现）
    const { result, restoreProblem } = await runMutationEntry(m, {
      root: ROOT,
      journalPath,
      journalEntries,
      ctestTimeoutSec,
    });
    if (restoreProblem) {
      // ★ journal 条目**故意留着**：源文件或 exe 还没回到基线 ⇒ 下次启动靠它继续/拒绝
      // ★ ⛔ 这里**不做**收尾的全量重建：源文件可能还是变异文 ⇒ 全量构建会把变异编进去
      //   （比"exe 陈旧"更糟）。交给下次启动的 `recoverMutationJournal`（它全量重建）。
      console.error(`\n✗ **还原失败**：${m.file} —— ${restoreProblem}。已中止（工作树可能被污染，请查 git diff）`);
      return 2;
    }
    results.push(result);
  }

  console.log('守卫自检（改坏一处常量 ⇒ 指定守卫是否当场红）：\n');
  for (const r of results) console.log(`  ${r.verdict}  ${r.what}`);
  const stale = results.filter((r) => r.stale);
  const goneRows = results.filter((r) => r.guardGone);
  const failed = results.filter((r) => !r.ok && !r.unverifiable && !r.stale && !r.guardGone);
  // ★ 四态：**超时**与**其它不可判定**分开计数/分开展示（⛔ 两者不许混，更不许混进"红"）。
  const timedOutRows = results.filter((r) => r.unverifiableKind === 'timeout');
  const otherUnver = results.filter((r) => r.unverifiable && r.unverifiableKind !== 'timeout');
  const unver = [...timedOutRows, ...otherUnver];
  const redCount = results.length - failed.length - unver.length - stale.length - goneRows.length;
  console.log(
    `\n${redCount}/${results.length} 条按预期变红` +
      (unver.length
        ? ` · ${unver.length} 条**不可判定**（超时 ${timedOutRows.length} / 其它 ${otherUnver.length}；` +
          '⛔ 不是"红"，也不算失败）'
        : '') +
      '。',
  );
  if (timedOutRows.length) {
    console.log(
      '⏭ **不可判定（超时）** —— 守卫在单测超时内没结束（进程树已收掉，已继续下一条）：\n' +
        '   ★ 超时**不是**「守卫红了」（它什么也没证明）。先查该守卫是否真会挂死；确属慢档就调大 `--ctest-timeout`。',
    );
    for (const u of timedOutRows) console.log(`  - ${u.what}（${u.guard}）：${u.ran?.skipReason ?? '（无原因）'}`);
  }
  if (otherUnver.length) {
    console.log('⏭ **不可判定（其它）** —— 这些守卫在**本机**跑不起来（不是"没抓住"）：');
    for (const u of otherUnver) console.log(`  - ${u.what}（${u.guard}）：${u.ran?.skipReason ?? '（无原因）'}`);
  }
  if (goneRows.length) {
    // ★ 单独一类：**守卫不存在** ≠ "守卫没红"、≠ "无法判定"。它必须响亮，因为跑起来会变成假绿。
    console.error('⛔ 这些变异的**守卫不存在**（守卫文件被删 / CTest 注册被删）—— 变异"红了"也什么也没证明（必须从清单里删掉，或改指仍存在的守卫）：');
    for (const g of goneRows) console.error(`  - ${g.file} → ${g.missingWhy}`);
    return finish(1);
  }
  if (stale.length) {
    console.error('⚠ 这些变异的**施加点已经不存在**（源文件改过 ⇒ 清单过期，等于什么也没验到）：');
    for (const s of stale) {
      console.error(`  - ${s.file}：找不到 ${JSON.stringify(s.from)}（本该由 ${s.guard} 抓）`);
    }
  }
  if (failed.length) {
    console.error('★ 这些守卫**没抓住**已知的破坏 ⇒ 它们不是"会红的守卫"（断言恒真？或压根没验那个常量）：');
    for (const f of failed) console.error(`  - ${f.what}（${f.guard}）`);
    return finish(1);
  }
  if (timedOutRows.length) {
    // ★ 超时 ⇒ **不可判定**，但也不能被 exit 0 掩盖：它意味着"这条守卫会红"这件事没被证明。
    //   ⛔ 不许把它当"通过"（假绿），也不许把它当"守卫没抓住"（冤枉守卫）—— 单列退出码 5。
    console.error(
      `✗ ${timedOutRows.length} 条 CTest 守卫**超时未结束**（不可判定(超时)，不是"红"）` +
        ' ⇒ 不能算通过；先查该守卫是否真会挂死，确属慢档再用 `--ctest-timeout <秒>` 调大。',
    );
    return finish(5);
  }
  if (unver.length && unver.length === results.length) {
    // ★ 全部条目都"无法判定（其它）"（构建目录不存在 / 资产缺失）≠ 通过：旧实现这里仍 exit 0，
    //   在没建 out/ 的机器上 `pnpm test:mutation` 会被读成"全部红了"。
    console.error(
      '✗ 全部 %d 条变异都无法判定（本机没有可跑的守卫）⇒ 不能算通过；先构建对应域 / 备齐资产再跑。',
      results.length,
    );
    return finish(4);
  }
  return finish(stale.length ? 1 : 0);
}

const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isDirectRun) {
  // ★ `main()` 现在是 async ⇒ 直接赋 Promise 会 `ERR_INVALID_ARG_TYPE`（`process.exitCode` 只认数字）。
  //   ⛔ `.catch` 绝不许落 0：那会把"内部错误"读成"全部按预期变红"。复用 2（还原失败 / 内部错误），
  //   与 `main()` 里还原失败那条同码同口径（工作树可能被污染 ⇒ 调用方本来就必须查 `git diff`）。
  main().then(
    (code) => {
      process.exitCode = code;
    },
    (err) => {
      console.error(`\n✗ 内部错误（工作树可能被污染，请查 git diff）：${err?.stack ?? err}`);
      process.exitCode = 2;
    },
  );
}

