// C1a 夹具：坏声明只丢自己，**不**升级成装载失败。
//   · settings-bad-spec：title 不是字符串 ⇒ spec 级 required 失败 ⇒ 整条丢弃 + warning。
//   · settings-normalize：entries 里 badType / badLabel 丢条目；nanMin 的 min 丢字段（条目保留）。
registerPlugin({
    name: "settings-bad-spec",
    settings: {
        domain: "test.bad-spec",
        title: 42,
        live: "run",
        entries: {},
    },
});

registerPlugin({
    name: "settings-normalize",
    settings: {
        domain: "test.normalize",
        title: "Normalize",
        live: "run",
        entries: {
            good: { type: "bool", label: "good", default: false },
            badType: { type: "string", label: "bad type" },
            badLabel: { type: "number", label: 7 },
            nanMin: { type: "number", label: "nan min", min: Number.NaN },
        },
    },
});
