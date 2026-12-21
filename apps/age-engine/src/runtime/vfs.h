// age-engine runtime · VFS: read-only install root + writable appdata overlay
//
// Layers and caches (all guarded by Vfs's own mutex, never a process-wide
// lock, and no guest code is called from here):
//
//   * install_root  — read-only installation tree (never written).
//   * appdata_root  — writable overlay.  Reads consult the overlay first and
//                     fall back to install_root; writes, deletes and mkdir go
//                     only to the overlay.  A write to a file that exists only
//                     in install_root is redirected to an overlay copy
//                     (copy-up; see resolve_for_write).
//   * directory name index — built lazily for a host directory on first
//                     access: one enumeration produces
//                     ascii_lower(name) -> { real_name, is_dir, ambiguous }.
//                     Later segment lookups are O(1) hash lookups; resolving
//                     never re-enumerates that directory in the same
//                     generation.
//   * positive / negative resolution caches — keyed by
//                     (normalized ASCII-lowercase relative path, must_exist).
//                     Positive is consulted first, then negative.  Each table
//                     holds at most kResolveCacheLimit entries; when it is
//                     full it is cleared wholesale so it cannot grow without
//                     bound.
//
// A successful write/delete/mkdir increments generation_ and clears all
// resolution caches and directory indexes.  Read-only probes (resolve/exists/
// is_directory/read_file) never increment generation_.  Root configuration
// changes (set_*_root) also clear the caches/indexes but do not bump
// generation_.
//
// The caches rely on two explicit assumptions: install_root is immutable
// while configured, and every overlay mutation goes through this class (or is
// followed by note_write_succeeded()).  Host-side changes that bypass both
// are outside the invalidation contract.
//
// Path rules: relative paths only (absolute / drive-rooted paths are
// rejected).  Both '/' and '\' separate segments; '.' is collapsed, '..'
// pops a segment and escaping above the root is rejected (never clamped).
// Case-insensitive matching folds ASCII A-Z only; other bytes must match
// exactly.  If two host entries fold to the same name (possible on a
// case-sensitive filesystem) the segment is ambiguous and resolution fails
// instead of guessing.  Empty paths and '.' are rejected.
//
// Overlay semantics intentionally have no whiteouts: removing an overlay file
// can expose an install file with the same name, and removing/renaming an
// install-only file fails (install_root is read-only).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace age::runtime {

class Vfs {
public:
    static constexpr std::size_t kResolveCacheLimit = 8192;

    // Result of resolve().  `in_overlay` is true when host_path lives under
    // appdata_root.  With must_exist == false a missing path may resolve to a
    // prospective overlay target; such a result has exists == false and
    // is_dir == false.
    struct Resolved {
        std::filesystem::path host_path;
        bool in_overlay = false;
        bool exists = false;
        bool is_dir = false;
    };

    // Read-only diagnostics.  Counters are cumulative over the lifetime of
    // this Vfs object; sizes are sampled by stats().
    struct Stats {
        std::uint64_t generation = 0;
        std::uint64_t positive_hits = 0;
        std::uint64_t negative_hits = 0;
        std::uint64_t positive_stores = 0;
        std::uint64_t negative_stores = 0;
        std::uint64_t positive_limit_clears = 0;
        std::uint64_t negative_limit_clears = 0;
        std::uint64_t dir_index_builds = 0;
        std::uint64_t dir_index_lookups = 0;
        std::size_t positive_entries = 0;
        std::size_t negative_entries = 0;
        std::size_t indexed_directories = 0;
    };

    Vfs() = default;
    ~Vfs() = default;

    Vfs(const Vfs&) = delete;
    Vfs& operator=(const Vfs&) = delete;
    Vfs(Vfs&&) = delete;
    Vfs& operator=(Vfs&&) = delete;

    // Root configuration.  A relative root is made absolute at set time
    // (against the host process's current directory).  An empty path
    // disables that layer.  Changing a root clears all resolution caches and
    // directory indexes but leaves generation_ unchanged.
    void set_install_root(const std::filesystem::path& root);
    void set_appdata_root(const std::filesystem::path& root);
    [[nodiscard]] std::filesystem::path install_root() const;
    [[nodiscard]] std::filesystem::path appdata_root() const;
    [[nodiscard]] bool overlay_enabled() const;

    // Resolves `relative` (see the path rules above).  Overlay wins over
    // install.  With must_exist == true a failure is returned when the path
    // is missing, ambiguous, or otherwise invalid.  With must_exist == false,
    // a path present in neither layer resolves to the overlay path where it
    // would be written (exists == false), provided the overlay is enabled.
    // Returns nullopt when no result exists.
    [[nodiscard]] std::optional<Resolved> resolve(const std::filesystem::path& relative,
                                                  bool must_exist = true);

    [[nodiscard]] bool exists(const std::filesystem::path& relative);
    [[nodiscard]] bool is_directory(const std::filesystem::path& relative);

    // Whole-file convenience operations.  read_file reads the view (overlay
    // first, then install) and returns nullopt if missing/directory/error.
    // write_file always writes the overlay (creating missing overlay parents),
    // leaving install_root untouched, and is a successful write for generation
    // invalidation purposes.
    [[nodiscard]] std::optional<std::string> read_file(const std::filesystem::path& relative);
    [[nodiscard]] bool write_file(const std::filesystem::path& relative, std::string_view bytes);

    // Creates `relative` as a directory in the overlay, including missing
    // parents.  Also materializes an overlay directory when install_root has
    // the directory but the overlay does not.  Returns true when the directory
    // exists after the call (whether newly created or already present).
    // Generation advances only if at least one directory was actually created.
    [[nodiscard]] bool create_directories(const std::filesystem::path& relative);

    // Deletes only overlay entries.  remove_file removes a regular file (not a
    // directory); remove_directory removes an empty directory.  Removing an
    // install-only entry fails without touching install_root.  Returns true
    // only when something was actually removed (and generation advances).
    [[nodiscard]] bool remove_file(const std::filesystem::path& relative);
    [[nodiscard]] bool remove_directory(const std::filesystem::path& relative);

    // Returns the overlay path a write should target.  Missing overlay parents
    // are created; an install-only directory is materialized in the overlay;
    // an install-only file is copied to the overlay when copy_up == true
    // (install bytes remain untouched).  The copy-up / directory creation is
    // reported as a successful mutation (generation advances).  If the overlay
    // target already exists, or only missing parents already existed, no
    // generation bump happens here.
    //
    // A caller that then writes through the returned host path itself must
    // call note_write_succeeded() after its write/mkdir/delete actually
    // succeeds; otherwise cached resolutions and directory indexes remain
    // stale.  Prefer write_file/create_directories/remove_* when possible.
    // Returns nullopt without an enabled overlay, for invalid paths, or when a
    // non-directory entry blocks a parent / the target is ambiguous.
    [[nodiscard]] std::optional<std::filesystem::path> resolve_for_write(
        const std::filesystem::path& relative, bool copy_up = true);

    // Publishes the invalidation for a successful write performed directly on
    // a host path returned by resolve_for_write(): bumps generation_ and
    // clears the resolution caches and directory indexes.  Call only after a
    // successful write/delete/mkdir.
    void note_write_succeeded();

    [[nodiscard]] std::uint64_t generation() const;
    [[nodiscard]] Stats stats() const;

private:
    struct CacheKey {
        std::string path;
        bool must_exist = true;
        [[nodiscard]] bool operator==(const CacheKey& other) const noexcept {
            return path == other.path && must_exist == other.must_exist;
        }
    };

    struct CacheKeyHash {
        [[nodiscard]] std::size_t operator()(const CacheKey& key) const noexcept;
    };

    struct PositiveEntry {
        std::uint64_t generation = 0;
        Resolved value;
    };

    struct DirEntry {
        std::filesystem::path real_name;
        bool is_dir = false;
        bool ambiguous = false;
    };

    struct DirIndex {
        std::uint64_t generation = 0;
        std::unordered_map<std::string, DirEntry> entries;
    };

    enum class LookupStatus : std::uint8_t {
        Ok,
        NotFound,
        Blocked,    // a non-directory ancestor exists
        Ambiguous,  // multiple host entries fold to the same name
    };

    struct LookupResult {
        LookupStatus status = LookupStatus::NotFound;
        std::filesystem::path host_path;
        bool is_dir = false;
        bool exists = false;
    };

    static std::string ascii_lower(std::string_view text);
    static std::optional<std::vector<std::string>> normalize_relative(
        const std::filesystem::path& relative);
    static std::filesystem::path normalize_root(const std::filesystem::path& root);
    static CacheKey make_cache_key(const std::vector<std::string>& segments, bool must_exist);

    // All *_locked helpers require mutex_ to be held.
    DirIndex* ensure_dir_index_locked(const std::filesystem::path& dir);
    LookupResult lookup_locked(const std::filesystem::path& root,
                               const std::vector<std::string>& segments,
                               bool allow_missing);
    bool proper_prefixes_writable_locked(const std::vector<std::string>& segments);
    bool resolve_locked(const std::vector<std::string>& segments, bool must_exist,
                        Resolved& out);
    void remember_positive_locked(const CacheKey& key, const Resolved& value);
    void remember_negative_locked(const CacheKey& key);
    void bump_generation_locked();
    void clear_caches_locked();

    mutable std::mutex mutex_;
    std::filesystem::path install_root_;
    std::filesystem::path appdata_root_;
    std::uint64_t generation_ = 0;

    std::unordered_map<CacheKey, PositiveEntry, CacheKeyHash> positive_cache_;
    std::unordered_map<CacheKey, std::uint64_t, CacheKeyHash> negative_cache_;
    std::unordered_map<std::string, DirIndex> directory_indexes_;
    Stats stats_;
};

}  // namespace age::runtime
