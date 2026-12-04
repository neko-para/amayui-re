# 🐞S3 gen-ascii-output 红：lift-gen 的 usage 文本混进非 ASCII（∀ / ③）

- id: REQ-01M8S795K0TYENQP1KFBN7EP2F
- type: bug
- status: done
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- verify: apps/emulator-lift/tests/lift_gen_ascii_output.cpp#gen-ascii-output
- repro: apps/emulator-lift/src/gen/lift_gen.cpp#usage
- severity: S3
- tags: [emulator-lift, tooling]

## 一句话

`gen-ascii-output`（155 条 CTest 里的第 138 条）红：`emulator-lift-gen` 的 usage 文本里混进了非 ASCII 字符
（`∀callee structured` 的 `∀` U+2200、`③` 等），而该用例的判据是 **usage 面必须纯 ASCII**（Windows 控制台编码）。
56 项检查红 3（`--help` / 无参 / 未知参数三种形态都打 usage）。

## 复现（2026-12-02 / win32 / HEAD `cf4153e`）

- `ctest --test-dir apps/emulator-lift/out --output-on-failure` ⇒ **155 总 / 154 pass / 1 fail / 0 skip**；
  单条 `ctest -R '^gen-ascii-output$'` ⇒ exit 8、3/56 红，0.21 s 可复现。
- 报错点：stdout 第 5672 字节为 `0xE2`（`∀`）。

## 归因（已证明）

- `apps/emulator-lift/src/gen/lift_gen.cpp#usage()` 的 usage 串里有：
  `` "  --s7-contagion-relax  explicit ON (the default): drop the `∀callee structured` call-graph closure\n" ``
  以及 `③ fixpoint` 里的 `③`。
- 由提交 **`c8217aa`**（2026-12-01，S7 传染解除）引入；`git merge-base --is-ancestor c8217aa HEAD` ⇒ exit 0。
- 守卫本身工作正常（不是假红 / 不是缺资产）：mac 快照 `CTX.md` 从未记过这条红，说明上一轮 mac 上没跑全量 ctest。

## 修法（已落）

- 只改**输出面**的措辞：`∀callee structured` → `` `all-callee structured` ``、`③ fixpoint` → `stage-3 fixpoint`。
- ⛔ 没有改弱判据（不加白名单、不截断检查范围）；⛔ 没有动源码注释里的中文（注释不进 stdout）。

## 判据 / 未做

- 判据 = `gen-ascii-output` 绿 + 全量 ctest **155/155 · 0 skip**。
- 未做：没有给"usage 必须纯 ASCII"加**编译期**检查（现在只有 CTest 一条）；若将来有第二个 exe 也打 usage，需要它自己的用例或一个共享的 `usage_is_ascii` 夹具 —— 那是另开的单，不在本单范围。
