#include "vfs.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

namespace age::runtime {
namespace {

std::string to_utf8(const std::u8string& text) {
    std::string result;
    result.reserve(text.size());
    for (const char8_t ch : text) {
        result.push_back(static_cast<char>(ch));
    }
    return result;
}

std::string path_to_utf8(const std::filesystem::path& path) {
    return to_utf8(path.u8string());
}

std::filesystem::path path_from_utf8(std::string_view text) {
    return std::filesystem::path{std::u8string(
        reinterpret_cast<const char8_t*>(text.data()), text.size())};
}

}  // namespace

std::string Vfs::ascii_lower(std::string_view text) {
    std::string result(text);
    for (char& ch : result) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return result;
}

std::optional<std::vector<std::string>> Vfs::normalize_relative(
    const std::filesystem::path& relative) {
    if (relative.empty() || relative.has_root_name() || relative.has_root_directory() ||
        relative.is_absolute()) {
        return std::nullopt;
    }

    // Generic form turns native separators into '/'.  Doing the backslash
    // replacement afterwards gives the same guest-path rules on POSIX hosts,
    // where '\' is not a separator.
    std::string text = to_utf8(relative.generic_u8string());
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    if (text.empty() || text.front() == '/') {
        return std::nullopt;
    }
    if (text.find('\0') != std::string::npos) {
        return std::nullopt;
    }

    std::vector<std::string> segments;
    std::size_t begin = 0;
    for (;;) {
        std::size_t slash = text.find('/', begin);
        if (slash == std::string::npos) {
            slash = text.size();
        }
        std::string part = text.substr(begin, slash - begin);
        if (part == "..") {
            if (segments.empty()) {
                return std::nullopt;  // escaping the root is never clamped
            }
            segments.pop_back();
        } else if (!part.empty() && part != ".") {
            segments.push_back(std::move(part));
        }
        if (slash == text.size()) {
            break;
        }
        begin = slash + 1;
    }
    if (segments.empty()) {
        return std::nullopt;
    }
    return segments;
}

std::filesystem::path Vfs::normalize_root(const std::filesystem::path& root) {
    if (root.empty()) {
        return {};
    }
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::absolute(root, ec);
    if (ec || absolute.empty()) {
        absolute = root;
    }
    return absolute.lexically_normal();
}

Vfs::CacheKey Vfs::make_cache_key(const std::vector<std::string>& segments, bool must_exist) {
    CacheKey key;
    key.must_exist = must_exist;
    std::size_t reserve = segments.empty() ? 0 : segments.size() - 1;
    for (const std::string& segment : segments) {
        reserve += segment.size();
    }
    key.path.reserve(reserve);
    for (std::size_t index = 0; index < segments.size(); ++index) {
        if (index != 0) {
            key.path.push_back('/');
        }
        key.path += ascii_lower(segments[index]);
    }
    return key;
}

std::size_t Vfs::CacheKeyHash::operator()(const CacheKey& key) const noexcept {
    std::size_t hash = static_cast<std::size_t>(1469598103934665603ull);
    const std::size_t prime = static_cast<std::size_t>(1099511628211ull);
    for (const char ch : key.path) {
        hash ^= static_cast<unsigned char>(ch);
        hash *= prime;
    }
    hash ^= key.must_exist ? static_cast<std::size_t>(0x9E3779B9u)
                           : static_cast<std::size_t>(0x85EBCA6Bu);
    hash *= prime;
    return hash;
}

void Vfs::set_install_root(const std::filesystem::path& root) {
    std::lock_guard<std::mutex> lock(mutex_);
    install_root_ = normalize_root(root);
    clear_caches_locked();
}

void Vfs::set_appdata_root(const std::filesystem::path& root) {
    std::lock_guard<std::mutex> lock(mutex_);
    appdata_root_ = normalize_root(root);
    clear_caches_locked();
}

std::filesystem::path Vfs::install_root() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return install_root_;
}

std::filesystem::path Vfs::appdata_root() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return appdata_root_;
}

bool Vfs::overlay_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !appdata_root_.empty();
}

void Vfs::clear_caches_locked() {
    positive_cache_.clear();
    negative_cache_.clear();
    directory_indexes_.clear();
}

void Vfs::bump_generation_locked() {
    ++generation_;
    clear_caches_locked();
}

Vfs::DirIndex* Vfs::ensure_dir_index_locked(const std::filesystem::path& dir) {
    const std::string key = path_to_utf8(dir.lexically_normal());
    const auto existing = directory_indexes_.find(key);
    if (existing != directory_indexes_.end()) {
        if (existing->second.generation == generation_) {
            return &existing->second;
        }
        directory_indexes_.erase(existing);
    }

    std::error_code ec;
    std::filesystem::directory_iterator iterator(
        dir, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) {
        // Missing / unreadable directories are not cached.  Caching every
        // failed probe directory would let the index itself grow without
        // bound; whole-path failures are covered by the negative cache.
        return nullptr;
    }

    DirIndex index;
    index.generation = generation_;
    while (iterator != std::filesystem::directory_iterator()) {
        const std::filesystem::directory_entry& entry = *iterator;
        std::error_code status_ec;
        const bool is_dir = entry.is_directory(status_ec);
        if (!status_ec) {
            const std::filesystem::path filename = entry.path().filename();
            const std::string folded = ascii_lower(path_to_utf8(filename));
            const auto inserted = index.entries.try_emplace(
                folded, DirEntry{filename, is_dir, false});
            if (!inserted.second) {
                // Two distinct host names fold to the same ASCII-lower name
                // (possible only on a case-sensitive filesystem).  Never pick
                // one by directory order; the lookup below reports ambiguity.
                inserted.first->second.ambiguous = true;
            }
        }
        iterator.increment(ec);
        if (ec) {
            // Partial enumeration is not a valid index; do not publish it.
            return nullptr;
        }
    }

    ++stats_.dir_index_builds;
    const auto stored = directory_indexes_.emplace(std::move(key), std::move(index));
    return &stored.first->second;
}

Vfs::LookupResult Vfs::lookup_locked(const std::filesystem::path& root,
                                     const std::vector<std::string>& segments,
                                     bool allow_missing) {
    LookupResult result;
    if (root.empty() || segments.empty()) {
        return result;
    }

    std::filesystem::path current = root;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        DirIndex* directory = ensure_dir_index_locked(current);
        if (directory == nullptr) {
            if (allow_missing) {
                std::filesystem::path target = current;
                for (std::size_t rest = index; rest < segments.size(); ++rest) {
                    target /= path_from_utf8(segments[rest]);
                }
                result.status = LookupStatus::Ok;
                result.host_path = std::move(target);
                result.exists = false;
                result.is_dir = false;
                return result;
            }
            return result;  // NotFound
        }

        ++stats_.dir_index_lookups;
        const auto found = directory->entries.find(ascii_lower(segments[index]));
        if (found == directory->entries.end()) {
            if (allow_missing) {
                std::filesystem::path target = current;
                for (std::size_t rest = index; rest < segments.size(); ++rest) {
                    target /= path_from_utf8(segments[rest]);
                }
                result.status = LookupStatus::Ok;
                result.host_path = std::move(target);
                result.exists = false;
                result.is_dir = false;
                return result;
            }
            return result;  // NotFound
        }
        if (found->second.ambiguous) {
            result.status = LookupStatus::Ambiguous;
            return result;
        }

        const bool last = (index + 1 == segments.size());
        if (!last && !found->second.is_dir) {
            result.status = LookupStatus::Blocked;
            return result;
        }
        current /= found->second.real_name;
        if (last) {
            result.status = LookupStatus::Ok;
            result.host_path = current;
            result.is_dir = found->second.is_dir;
            result.exists = true;
            return result;
        }
    }
    return result;  // unreachable for non-empty segments
}

bool Vfs::proper_prefixes_writable_locked(const std::vector<std::string>& segments) {
    std::vector<std::string> prefix;
    prefix.reserve(segments.size());
    for (std::size_t count = 1; count < segments.size(); ++count) {
        prefix.push_back(segments[count - 1]);
        if (!appdata_root_.empty()) {
            const LookupResult overlay = lookup_locked(appdata_root_, prefix, false);
            if (overlay.status == LookupStatus::Ambiguous ||
                overlay.status == LookupStatus::Blocked) {
                return false;
            }
            if (overlay.status == LookupStatus::Ok) {
                if (!overlay.is_dir) {
                    return false;
                }
                continue;  // overlay directory shadows whatever install has
            }
        }
        if (!install_root_.empty()) {
            const LookupResult install = lookup_locked(install_root_, prefix, false);
            if (install.status == LookupStatus::Ambiguous ||
                install.status == LookupStatus::Blocked) {
                return false;
            }
            if (install.status == LookupStatus::Ok && !install.is_dir) {
                return false;
            }
        }
    }
    return true;
}

bool Vfs::resolve_locked(const std::vector<std::string>& segments, bool must_exist,
                         Resolved& out) {
    if (!appdata_root_.empty()) {
        const LookupResult overlay = lookup_locked(appdata_root_, segments, false);
        if (overlay.status == LookupStatus::Ok) {
            out.host_path = overlay.host_path;
            out.in_overlay = true;
            out.exists = true;
            out.is_dir = overlay.is_dir;
            return true;
        }
        if (overlay.status == LookupStatus::Ambiguous) {
            return false;
        }
    }

    if (!install_root_.empty()) {
        const LookupResult install = lookup_locked(install_root_, segments, false);
        if (install.status == LookupStatus::Ok) {
            out.host_path = install.host_path;
            out.in_overlay = false;
            out.exists = true;
            out.is_dir = install.is_dir;
            return true;
        }
        if (install.status == LookupStatus::Ambiguous) {
            return false;
        }
    }

    if (!must_exist && !appdata_root_.empty()) {
        const LookupResult target = lookup_locked(appdata_root_, segments, true);
        if (target.status == LookupStatus::Ok && !target.exists) {
            out.host_path = target.host_path;
            out.in_overlay = true;
            out.exists = false;
            out.is_dir = false;
            return true;
        }
    }
    return false;
}

void Vfs::remember_positive_locked(const CacheKey& key, const Resolved& value) {
    if (positive_cache_.size() >= kResolveCacheLimit) {
        positive_cache_.clear();
        ++stats_.positive_limit_clears;
    }
    positive_cache_[key] = PositiveEntry{generation_, value};
    ++stats_.positive_stores;
}

void Vfs::remember_negative_locked(const CacheKey& key) {
    if (negative_cache_.size() >= kResolveCacheLimit) {
        negative_cache_.clear();
        ++stats_.negative_limit_clears;
    }
    negative_cache_[key] = generation_;
    ++stats_.negative_stores;
}

std::optional<Vfs::Resolved> Vfs::resolve(const std::filesystem::path& relative,
                                          bool must_exist) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return std::nullopt;
    }
    const CacheKey key = make_cache_key(*normalized, must_exist);

    std::lock_guard<std::mutex> lock(mutex_);
    const auto positive = positive_cache_.find(key);
    if (positive != positive_cache_.end()) {
        if (positive->second.generation == generation_) {
            ++stats_.positive_hits;
            return positive->second.value;
        }
        positive_cache_.erase(positive);
    }
    const auto negative = negative_cache_.find(key);
    if (negative != negative_cache_.end()) {
        if (negative->second == generation_) {
            ++stats_.negative_hits;
            return std::nullopt;
        }
        negative_cache_.erase(negative);
    }

    Resolved value;
    if (resolve_locked(*normalized, must_exist, value)) {
        remember_positive_locked(key, value);
        return value;
    }
    remember_negative_locked(key);
    return std::nullopt;
}

bool Vfs::exists(const std::filesystem::path& relative) {
    const auto resolved = resolve(relative, true);
    return resolved.has_value() && resolved->exists;
}

bool Vfs::is_directory(const std::filesystem::path& relative) {
    const auto resolved = resolve(relative, true);
    return resolved.has_value() && resolved->is_dir;
}

std::optional<std::string> Vfs::read_file(const std::filesystem::path& relative) {
    const auto resolved = resolve(relative, true);
    if (!resolved || !resolved->exists || resolved->is_dir) {
        return std::nullopt;
    }
    std::ifstream stream(resolved->host_path, std::ios::binary);
    if (!stream.is_open()) {
        return std::nullopt;
    }
    std::string contents;
    char buffer[4096];
    while (stream.good()) {
        stream.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
        const std::streamsize count = stream.gcount();
        if (count > 0) {
            contents.append(buffer, static_cast<std::size_t>(count));
        }
    }
    if (stream.bad()) {
        return std::nullopt;
    }
    return contents;
}

bool Vfs::write_file(const std::filesystem::path& relative, std::string_view bytes) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (appdata_root_.empty()) {
        return false;
    }
    const std::vector<std::string>& segments = *normalized;
    if (!proper_prefixes_writable_locked(segments)) {
        return false;
    }

    const LookupResult overlay = lookup_locked(appdata_root_, segments, false);
    if (overlay.status == LookupStatus::Ambiguous || overlay.status == LookupStatus::Blocked) {
        return false;
    }
    if (overlay.status == LookupStatus::Ok && overlay.is_dir) {
        return false;
    }
    if (overlay.status != LookupStatus::Ok) {
        const LookupResult install = lookup_locked(install_root_, segments, false);
        if (install.status == LookupStatus::Ambiguous ||
            install.status == LookupStatus::Blocked) {
            return false;
        }
        if (install.status == LookupStatus::Ok && install.is_dir) {
            return false;
        }
    }

    std::filesystem::path host_path;
    if (overlay.status == LookupStatus::Ok) {
        host_path = overlay.host_path;  // overwrite an existing overlay file
    } else {
        const LookupResult target = lookup_locked(appdata_root_, segments, true);
        if (target.status != LookupStatus::Ok || target.exists) {
            return false;
        }
        host_path = target.host_path;
    }

    std::error_code ec;
    const bool made_parents = std::filesystem::create_directories(host_path.parent_path(), ec);
    if (ec) {
        if (made_parents) {
            bump_generation_locked();
        }
        return false;
    }

    bool wrote = false;
    {
        std::ofstream stream(host_path, std::ios::binary | std::ios::trunc);
        if (stream.is_open()) {
            if (!bytes.empty()) {
                stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            }
            stream.close();
            wrote = !stream.fail();
        }
    }

    if (wrote) {
        bump_generation_locked();
        return true;
    }
    if (made_parents) {
        bump_generation_locked();
    }
    return false;
}

bool Vfs::create_directories(const std::filesystem::path& relative) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (appdata_root_.empty()) {
        return false;
    }
    const std::vector<std::string>& segments = *normalized;
    if (!proper_prefixes_writable_locked(segments)) {
        return false;
    }

    const LookupResult overlay = lookup_locked(appdata_root_, segments, false);
    if (overlay.status == LookupStatus::Ambiguous || overlay.status == LookupStatus::Blocked) {
        return false;
    }
    if (overlay.status == LookupStatus::Ok) {
        return overlay.is_dir;
    }

    const LookupResult install = lookup_locked(install_root_, segments, false);
    if (install.status == LookupStatus::Ambiguous || install.status == LookupStatus::Blocked) {
        return false;
    }
    if (install.status == LookupStatus::Ok && !install.is_dir) {
        return false;
    }

    const LookupResult target = lookup_locked(appdata_root_, segments, true);
    if (target.status != LookupStatus::Ok || target.exists) {
        return false;
    }

    std::error_code ec;
    const bool created = std::filesystem::create_directories(target.host_path, ec);
    if (ec) {
        if (created) {
            bump_generation_locked();
        }
        return false;
    }
    if (created) {
        bump_generation_locked();
    }
    return true;
}

bool Vfs::remove_file(const std::filesystem::path& relative) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (appdata_root_.empty()) {
        return false;
    }
    const LookupResult overlay = lookup_locked(appdata_root_, *normalized, false);
    if (overlay.status != LookupStatus::Ok || overlay.is_dir) {
        return false;
    }
    std::error_code ec;
    const bool removed = std::filesystem::remove(overlay.host_path, ec);
    if (ec || !removed) {
        return false;
    }
    bump_generation_locked();
    return true;
}

bool Vfs::remove_directory(const std::filesystem::path& relative) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (appdata_root_.empty()) {
        return false;
    }
    const LookupResult overlay = lookup_locked(appdata_root_, *normalized, false);
    if (overlay.status != LookupStatus::Ok || !overlay.is_dir) {
        return false;
    }
    std::error_code ec;
    const bool removed = std::filesystem::remove(overlay.host_path, ec);
    if (ec || !removed) {
        return false;
    }
    bump_generation_locked();
    return true;
}

std::optional<std::filesystem::path> Vfs::resolve_for_write(
    const std::filesystem::path& relative, bool copy_up) {
    const auto normalized = normalize_relative(relative);
    if (!normalized) {
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (appdata_root_.empty()) {
        return std::nullopt;
    }
    const std::vector<std::string>& segments = *normalized;
    if (!proper_prefixes_writable_locked(segments)) {
        return std::nullopt;
    }

    const LookupResult overlay = lookup_locked(appdata_root_, segments, false);
    if (overlay.status == LookupStatus::Ambiguous || overlay.status == LookupStatus::Blocked) {
        return std::nullopt;
    }
    if (overlay.status == LookupStatus::Ok) {
        return overlay.host_path;
    }

    const LookupResult install = lookup_locked(install_root_, segments, false);
    if (install.status == LookupStatus::Ambiguous || install.status == LookupStatus::Blocked) {
        return std::nullopt;
    }

    const LookupResult target = lookup_locked(appdata_root_, segments, true);
    if (target.status != LookupStatus::Ok || target.exists) {
        return std::nullopt;
    }
    const std::filesystem::path host = target.host_path;

    std::error_code ec;
    if (install.status == LookupStatus::Ok && install.is_dir) {
        const bool created = std::filesystem::create_directories(host, ec);
        if (ec) {
            if (created) {
                bump_generation_locked();
            }
            return std::nullopt;
        }
        if (created) {
            bump_generation_locked();
        }
        return host;
    }

    const bool made_parents =
        std::filesystem::create_directories(host.parent_path(), ec);
    if (ec) {
        if (made_parents) {
            bump_generation_locked();
        }
        return std::nullopt;
    }

    if (install.status == LookupStatus::Ok) {
        if (copy_up) {
            std::error_code copy_ec;
            const bool copied = std::filesystem::copy_file(
                install.host_path, host, std::filesystem::copy_options::none, copy_ec);
            if (copy_ec || !copied) {
                if (made_parents) {
                    bump_generation_locked();
                }
                return std::nullopt;
            }
            bump_generation_locked();
            return host;
        }
        if (made_parents) {
            bump_generation_locked();
        }
        return host;
    }

    // Missing in both layers: the caller creates the new file.
    if (made_parents) {
        bump_generation_locked();
    }
    return host;
}

void Vfs::note_write_succeeded() {
    std::lock_guard<std::mutex> lock(mutex_);
    bump_generation_locked();
}

std::uint64_t Vfs::generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return generation_;
}

Vfs::Stats Vfs::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats snapshot = stats_;
    snapshot.generation = generation_;
    snapshot.positive_entries = positive_cache_.size();
    snapshot.negative_entries = negative_cache_.size();
    snapshot.indexed_directories = directory_indexes_.size();
    return snapshot;
}

}  // namespace age::runtime
