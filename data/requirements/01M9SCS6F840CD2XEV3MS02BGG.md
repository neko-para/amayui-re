# 🐞S3 工具侧守卫红 · make-rep-pe.mjs 被「EA→偏移只有一条路」判为第二处 PE 节表解析

- id: REQ-01M9SCS6F840CD2XEV3MS02BGG
- type: bug
- status: done
- parent: REQ-01M7JHSFB2SSBBNSJ82YDED8M1
- verify: tools/test/ledger.test.mjs#EA → 文件偏移只有一条路
- repro: tools/test/ledger.test.mjs#★ EA → 文件偏移只有一条路
- severity: S3
- tags: [tools, guard]

## 一句话

`tools/test/ledger.test.mjs` 的「EA → 文件偏移只有一条路」守卫在 HEAD `948ad38e` 上**红**：
`tools/make-rep-pe.mjs`（M45-2 的合成 PE 夹具**生成器**，`5620d3f2`）含 PE 签名串与 `e_lfanew@0x3C`，
被**文本特征**判据算成"第二处 PE 节表解析"。

## 读数（复现命令 + 输出）

```bash
node --test tools/test/ledger.test.mjs        # 2026-12-14 · macOS arm64 · HEAD 948ad38e
# ⇒ ✖ ★ EA → 文件偏移只有一条路…
#    actual:   [ 'tools/lib/ledger.mjs', 'tools/make-rep-pe.mjs' ]
#    expected: [ 'tools/lib/ledger.mjs' ]
#    （该文件其余条目全绿）
```

⇒ 这是 `pnpm verify` 的既有红，**之前没有单**（CTX §4.3 记过"需要给一个落点"）。

## 为什么不是"放宽守卫"

守卫的意图是"**EA → 文件偏移只有一个实现**"（`resolveAnchor` → `peOffsetOf`）：两条路会在某些记录上
给出不同的数，而"带 sha256 的锚 = 这条观察没被换掉"会在两条路之间**静默失真**（绿而错）。
`make-rep-pe.mjs` 是**写** PE 的夹具生成器，不是第二条 EA→偏移解析路径 —— 但判据是文本特征
（`/readUInt32LE\(\s*0x3c\s*\)/` 与 `/'PE\0\0'/`），写侧与读侧分不开。

## 处置（已裁决方向）

**保住判据强度**：让夹具生成器不再出现那两个特征串。首选 = 从 `tools/lib/ledger.mjs` 导出一个极小的
"PE 头写入"helper（或把签名常量拆成不含连续特征串的形式），夹具生成器只调用它。
⛔ **不许**把 `tools/make-rep-pe.mjs` 加进守卫的例外清单 —— 那会让守卫退化成一份 Markdown
（§10 三问：这条守卫守的正是"静默用错偏移"，放宽它 = 让错误静默通过）。

## 收口判据

`node --test tools/test/ledger.test.mjs` 全绿，且守卫的 `FEATURES` 判据**未被削弱**
（偏差 = 不红就换绿；验收时看 diff 里 `ledger.test.mjs` 有没有动 `FEATURES` / 例外清单）。
