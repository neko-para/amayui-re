// scripts/plugins/lib/format.ts —— 日志 / 显示用的纯格式化（⛔ 不是位置常量；位置只在 `./engine/positions/<SCRIPT>.ts`）

/**
 * 十进制 → `0x…`（**日志用**；⛔ 不是位置常量 —— 位置只在 `./engine/positions/<SCRIPT>.ts`）。
 *
 * ★ 2026-11-25 起**导出**：`../field-point-visible.ts` 曾抄了一份逐字相同的实现（两份日志格式
 *   会各自漂）。⛔ 不要把它当"十六进制解析"用（`types` 的 hex 串是 `parseTypes` 的事）。
 *
 * @param value 非负 / 负数都按 32 位无符号打印（`>>> 0`）。
 */
export function hex(value: number): string {
    return "0x" + (value >>> 0).toString(16);
}
