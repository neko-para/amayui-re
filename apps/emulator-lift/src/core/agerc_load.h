// emulator-lift · AGERC.DLL 当**真实 guest 模块**装载（`Machine::loadAgercModule` 的纯函数体）
//
// ★ 为什么要有这个文件：AGERC 的装载（读 PE → 选一个不与现有 guest 布局冲突的 base →
//   `mapPeImageAt`）是**产品与测试共用的同一份逻辑**。它原来只写在 `interp/machine.cpp` 的
//   `Machine::loadAgercModule` 里 ⇒ 解释器退役后（P0b）测试面无法再复用它（`agerc-module`
//   这条 CTest 的判据必须继续守在"AGERC 真的被映射进 guest"上）。⇒ 把**函数体**原样提出来，
//   输入只剩"guest 内存 + 布局 + 可选主镜像 + 进程 VA 区间 + 路径"。
//
// ⛔ 语义（选基址规则 / 冲突表 / 错误文本）与原来的 `Machine::loadAgercModule` **逐字相同**：
//   搬动只改"这些字段从哪来"，不改任何一条判断。`Machine::loadAgercModule` 现在只是调本函数
//   并把结果接回它自己的成员 / `cpu_.shim`。
#pragma once

#include <cstdint>
#include <string>

#include "core/image.h"

namespace lift {

// `loadAgercModuleImage` 的产物：已读入并映射进 guest 的镜像 + 它的真实模块基址（= HINSTANCE）。
struct LoadedAgerc {
    PeImage image;
    std::uint32_t base = 0;
};

// 把 `path` 指向的 PE 映射成一个**不与现有 guest 布局冲突**的模块。
// ★ 输入口径：
//   · `main_image` = 已装载的主镜像（没有 ⇒ nullptr；有 ⇒ 它的 `[image_base, +size_of_image)` 进冲突表）；
//   · `va_cursor` / `va_limit` = 进程 bump 区（`ProcessState` 的字段；没有 ⇒ 两个 0）。
// ★ 失败时 `err` 带上原来的四段前缀（`读/解析 PE` / `校验 PE` / `选基址` / `映射镜像`）。
bool loadAgercModuleImage(GuestMemory& mem, const GuestLayout& layout, const PeImage* main_image,
                          std::uint32_t va_cursor, std::uint32_t va_limit, const std::string& path,
                          LoadedAgerc* out, std::string* err);

}  // namespace lift
