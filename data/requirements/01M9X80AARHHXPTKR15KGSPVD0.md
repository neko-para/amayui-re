# D-ABI 的 fs:/gs: 覆盖边界：LEA / rep-string 语义未实现（U1 后）

- id: REQ-01M9X80AARHHXPTKR15KGSPVD0
- type: req
- status: open
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- tags: [emulator-lift, aot, fsgs]

## 收什么

U1（`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K`，`3e2f3ef7`）删除了 D-ABI 对 fs/gs 内存操作数的整类 gate，因此 D 体也会接受 `lea` 与 rep-string（`movs/stos/scas/cmps`）的 fs/gs 前缀。但这两类语义并未覆盖：`FnEmit::eaOf` 会把段基址加到 LEA 的 EA（x86 的 LEA 忽略段前缀；U 体现有路径同形），rep-string 的 D 快路径（`@lift_proto_rep_bulk`）也不读段基址。真实 1,332 根中无此形态；U1 未实现、也不声称支持。

## 判据（实现后）

- 若支持：按 opcode 补语义（LEA 忽略段前缀；rep-string 按真实段基址）并加具名守卫/夹具（fs/gs 非零偏移、回绕、字符串操作）；ON split=8 指纹不变。
- 若不支持：对这两类形态保留点名 gate，避免 silent accept；同步更新 U1/U2 文档的覆盖口径。

## 未做

- 未实现、未验证；U1 只覆盖 32 位 `mov` 的 `fs:0` 读写。
