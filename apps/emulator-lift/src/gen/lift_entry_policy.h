// emulator-lift · C1b-1（2026-12-16）：C1 目标入口模型的**唯一** U 例外 policy
//
// 4 个 U 例外组件（整组件保留，不拆分；用户 2026-12-16 裁决）：
//   0x0041389A U-seh · 0x00513B90 U-seh · 0x004BA6B0 U-hook · 0x004BA890 U-hook
//
// ★ 本文件是分类 / 诊断 / 未来目标入口的**唯一来源**：
//   · 不含 CLI、不含运行时选择、不参与默认发射切换（C1b-1 不改默认生成物）；
//   · 目标符号面：普通 D root = `lift_d_<root>`，U 例外 root = `u_<root>`（前缀也在这里）；
//   · ⛔ 0x004BB51C 不是 root：它是 0x004BA890 内部的 entry（0x004BA718 / 0x004BAA33 /
//     0x004BB412 同理）；`c1aKnownSehEas()` 与 C1a 的 `known[]` 诊断角色不要与这份 root
//     policy 合并（它们各自表达"已知落点"，不是"继承 U-ABI 的组件"）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <set>

namespace lift {
namespace aot {

enum class UExceptionKind : std::uint8_t {
    None = 0,
    Seh = 1,
    Hook = 2,
};

struct UExceptionDesc {
    std::uint32_t root = 0;
    UExceptionKind kind = UExceptionKind::None;
    const char* tag = "none";  // "U-seh" / "U-hook"
};

inline constexpr UExceptionDesc kUExceptionPolicy[] = {
    {0x0041389Au, UExceptionKind::Seh, "U-seh"},
    {0x00513B90u, UExceptionKind::Seh, "U-seh"},
    {0x004BA6B0u, UExceptionKind::Hook, "U-hook"},
    {0x004BA890u, UExceptionKind::Hook, "U-hook"},
};
inline constexpr std::size_t kUExceptionCount =
    sizeof(kUExceptionPolicy) / sizeof(kUExceptionPolicy[0]);

// root → kind（非 U 例外 ⇒ None）。纯分类，不读任何全局状态。
inline constexpr UExceptionKind uExceptionKind(std::uint32_t root) {
    for (const UExceptionDesc& e : kUExceptionPolicy) {
        if (e.root == root) return e.kind;
    }
    return UExceptionKind::None;
}

inline constexpr bool isUExceptionRoot(std::uint32_t root) {
    return uExceptionKind(root) != UExceptionKind::None;
}

// owner 级：该分量 root 是否属于 policy 的 4 个 U 例外组件之一。
inline constexpr bool isInUExceptionComponent(std::uint32_t owner_root) {
    return isUExceptionRoot(owner_root);
}

// entry 级：`ea` 必须是 `owner_root` 的**真实 entry**（调用方传入 owner 分量的完整 entries
// 容器，例如 `GenComponent::entries`），且该 owner 必须是 policy 的 U 例外 root。
// ⚠ root 自己也属于 entries（4 个 U 组件共 4 root + 164 非 root entries）。
// ⛔ 不要退化成“任意非零 EA + U owner 就 true”：entry 归属必须查 membership。
template <typename Entries>
inline bool isUExceptionEntry(std::uint32_t ea, std::uint32_t owner_root,
                              const Entries& owner_entries) {
    if (ea == 0 || !isInUExceptionComponent(owner_root)) return false;
    for (const auto& entry : owner_entries) {
        if (static_cast<std::uint32_t>(entry) == ea) return true;
    }
    return false;
}

inline constexpr const char* uExceptionTag(UExceptionKind kind) {
    return kind == UExceptionKind::Seh    ? "U-seh"
           : kind == UExceptionKind::Hook ? "U-hook"
                                          : "none";
}

// 目标入口符号前缀（C1b-2+3 的 `@lift_d_<root>` / `@u_<root>`；C1b-1 仅建立符号面，不改发射）。
inline constexpr const char* kHostDEntryPrefix = "lift_d_";
inline constexpr const char* kUEntryPrefix = "u_";

inline constexpr const char* entryNamePrefix(std::uint32_t owner_root) {
    return isUExceptionRoot(owner_root) ? kUEntryPrefix : kHostDEntryPrefix;
}

// 唯一 root 集合（由上面的 policy 表派生；供诊断/审计做 membership 查，⛔ 不另写一份字面量）。
inline const std::set<std::uint32_t>& uExceptionRoots() {
    static const std::set<std::uint32_t> roots = [] {
        std::set<std::uint32_t> out;
        for (const UExceptionDesc& e : kUExceptionPolicy) out.insert(e.root);
        return out;
    }();
    return roots;
}

}  // namespace aot
}  // namespace lift
