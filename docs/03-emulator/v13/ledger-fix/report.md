# ledger 红修复报告（REQ-01M9SCS6F840CD2XEV3MS02BGG）

日期：2026-12-14 · 平台：macOS arm64 · Node v24.16.0
提交：`cf4f492f` `fix(tools): write the synthetic PE signature as bytes, not a text literal`（单提交，只含 `tools/make-rep-pe.mjs`）

## 1. 命中的 FEATURE（两个都查过）

守卫：`tools/test/ledger.test.mjs:1066`（未改动，`git diff HEAD~1 -- tools/test/ledger.test.mjs` 为空）
特征串：`FEATURES = [/readUInt32LE\(\s*0x3c\s*\)/, /'PE\\0\\0'/]`

用同一组 regex 对 `tools/*.mjs`（非递归顶层；扫描器本身跳过 `tools/test/**`）逐文件扫描：

| # | 特征 | 结果 |
|---|---|---|
| 0 | `readUInt32LE(0x3c)` | **未命中**。`make-rep-pe.mjs` 走的是自己的 `u32()` helper（`u32(0x40, 0x3C)`），源码里没有对 Buffer 直接调 `readUInt32LE(0x3c)` |
| 1 | `'PE\0\0'` | **命中** `tools/make-rep-pe.mjs:27`（原文 `b.write('PE\0\0', 0x40, 'ascii');`） |

## 2. 改法（保住判据强度，⛔ 未加例外、未放宽 FEATURES、未缩扫描范围）

`tools/make-rep-pe.mjs` 是 M45-2 的合成 PE **写出器**（只 `writeUInt*`，没有任何节表解析）。把签名从
字符串字面量改成逐字节写：

```js
// PE 签名（0x50 0x45 0x00 0x00）：按字节写。
// 为什么不写字面量：`tools/test/ledger.test.mjs` 的"EA → 文件偏移只有一条路"守卫用两个文本特征串
// 判"工具侧有没有第二处 PE 节表解析"；本文件只**写** PE、不解节表，但字面量会让它被误判。
u8(0x50, 0x40);
u8(0x45, 0x41);
u8(0x00, 0x42);
u8(0x00, 0x43);
```

改后重扫：两个特征串在 `tools/**`（除 `tools/test`）均 **0 命中**。

## 3. 产物逐字节不变（cmp 读数）

改前 / 改后各跑一次生成器：

```
$ node tools/make-rep-pe.mjs .tmp/ledger-fix/before.exe
wrote .tmp/ledger-fix/before.exe (1024 B; rep stosd root @ 0x401000)
$ node tools/make-rep-pe.mjs .tmp/ledger-fix/after.exe
wrote .tmp/ledger-fix/after.exe (1024 B; rep stosd root @ 0x401000)

$ cmp .tmp/ledger-fix/before.exe .tmp/ledger-fix/after.exe
$ echo $?
0

$ shasum -a 256 .tmp/ledger-fix/before.exe .tmp/ledger-fix/after.exe
d6e97cd772518fe75b6c116edd415fd646b42f05e61f6529e083df7ef6823ccb  before.exe
d6e97cd772518fe75b6c116edd415fd646b42f05e61f6529e083df7ef6823ccb  after.exe
```

⇒ `cmp` 无输出、exit 0，两份 PE **逐字节相同**（sha256 相同）。

## 4. 守卫仍然有效（临时探针，两次分别测两个特征，用完即删）

探针文件：`tools/zz-ledger-guard-probe.mjs`（临时，跑完 `rm`；`git status` 收尾干净）。
两个特征**分别**单独放一个探针，确认守卫没被"改成看不见特征"这种改法弄钝。

### 4.1 探针 A：含 `'PE\0\0'`

```
$ node --test tools/test/ledger.test.mjs
...
✖ ★ EA → 文件偏移只有一条路：除 `tools/lib/ledger.mjs` 外，工具侧不许自己解析 PE 节表 (18.80425ms)
...
✖ failing tests:

test at tools/test/ledger.test.mjs:1066:1
✖ ★ EA → 文件偏移只有一条路：除 `tools/lib/ledger.mjs` 外，工具侧不许自己解析 PE 节表 (18.80425ms)
  AssertionError [ERR_ASSERTION]: 工具侧出现了**第二处** PE 节表解析 ⇒ "add 与 validate 同一个数"不再由结构保证：
    - tools/lib/ledger.mjs
    - tools/zz-ledger-guard-probe.mjs

    actual: [ 'tools/lib/ledger.mjs', 'tools/zz-ledger-guard-probe.mjs' ],
    expected: [ 'tools/lib/ledger.mjs' ],
```

退出码 1（`✖` 命中，actual 里点名探针文件）。完整日志：`.tmp/ledger-fix/probe-pe.log`。

### 4.2 探针 B：含 `readUInt32LE(0x3c)`

```
✖ ★ EA → 文件偏移只有一条路：除 `tools/lib/ledger.mjs` 外，工具侧不许自己解析 PE 节表 (20.8805ms)
...
    actual: [ 'tools/lib/ledger.mjs', 'tools/zz-ledger-guard-probe.mjs' ],
    expected: [ 'tools/lib/ledger.mjs' ],
```

退出码 1（同样点名探针）。完整日志：`.tmp/ledger-fix/probe-e_lfanew.log`。

### 4.3 删除探针后

`rm tools/zz-ledger-guard-probe.mjs` ⇒ 再跑即绿（见下），并确认文件已不存在。

## 5. 全文件绿读数

```
$ node --test tools/test/ledger.test.mjs
ℹ tests 41
ℹ pass 41
ℹ fail 0
ℹ skipped 0
```

退出码 0。环境无 skip（本仓要求缺席用 `t.skip`，本次 0 skip）。完整日志：`.tmp/ledger-fix/final.log`。

按 AGENTS.md §18，只跑了改动面需要的这条具名用例，**没有**跑全量 `pnpm test` / `pnpm verify` / CTest。

## 6. 收尾状态

- `git status --porcelain` ⇒ 空（干净）。
- `git show --stat HEAD` ⇒ 仅 `tools/make-rep-pe.mjs | 9 +++++++--`（7 增 2 删）。
- 未改 `tools/test/ledger.test.mjs`、未改 `FEATURES`、未把 `make-rep-pe.mjs` 加进例外清单。
- 未触碰 `data/**` `docs/**` `corpus/**` `apps/**`。
