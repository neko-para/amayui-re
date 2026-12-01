// region_b_model.mjs —— region B「可实现集」普查：在 region_census 的可删 store 上再叠一层实现判据。
// 算什么：b1 = 只算 slot 0..7（slot 8 不跨块）；b2 = 目标块必须能靠 A 式 seed / phi 拿到值（否则那条 store 必须保留）；再拆「S1 本来就能删」vs「只有 B 的 SSA/phi 才删得掉」。
// 判据用途：`data/requirements/01M8RK24WM5Y6DS3HPT0Q3QN2X.md`「B 级 · 模型」「落地顺序与 Gate」：Gate 0 用它核 `total` 上界 / deny 桶 / over-s1（阈值只在需求单里，⛔ 本文件不抄数）。
// 怎么跑：`node apps/emulator-lift/scripts/analysis/region_b_model.mjs [--parts DIR] [--json] [--out DIR]`；相对路径相对仓库根（⛔ 不依赖 cwd），只用 node stdlib。
// 实现：**复用 `region_census.mjs`**（同一份解析 / 支配 / 流量）；等价性分别对归档 `region_census.py` 与未归档的 `region_b_model.py`（.tmp 里的 fork）见证。
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { censusMain } from './region_census.mjs';

if (process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url))) {
    process.exitCode = censusMain(process.argv.slice(2), { regionB: true, prog: 'region_b_model' });
}
