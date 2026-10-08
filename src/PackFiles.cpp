#include "BedrockJsonUI/PackFiles.hpp"
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
namespace fs = std::filesystem;
extern "C" {
void* ba_open(const unsigned char*, size_t, char*, size_t);
size_t ba_count(const void*);
bool ba_entry(const void*, size_t, const unsigned char**, size_t*, const unsigned char**, size_t*);
void ba_close(void*);
}
namespace bedrock::jsonui {
namespace {
std::string diskRead(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(file), {}};
}
bool regular(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
bool safe(const fs::path& p) {
    if (p.empty() || p.is_absolute() || p.has_root_name())
        return false;
    for (const auto& part : p)
        if (part == ".." || part == ".")
            return false;
    const auto text = p.generic_string();
    return text.find('\0') == std::string::npos && text.find('\\') == std::string::npos &&
           text.find(':') == std::string::npos;
}
struct Archive {
    std::unique_ptr<void, decltype(&ba_close)> handle{nullptr, ba_close};
    std::map<std::string, std::string_view, std::less<>> entries;
    size_t bytes = 0;
    explicit Archive(const fs::path& path) {
        if (fs::file_size(path) > 512ull * 1024 * 1024)
            throw std::runtime_error("Archive exceeds 512 MiB: " + path.string());
        auto input = diskRead(path);
        char error[1024]{};
        handle.reset(ba_open(reinterpret_cast<const unsigned char*>(input.data()), input.size(), error,
                             sizeof(error)));
        if (!handle)
            throw std::runtime_error(path.string() + ": " + error);
        for (size_t i = 0; i < ba_count(handle.get()); ++i) {
            const unsigned char *name, *data;
            size_t nameSize, size;
            if (!ba_entry(handle.get(), i, &name, &nameSize, &data, &size))
                continue;
            bytes += size;
            std::string key(reinterpret_cast<const char*>(name), nameSize);
            if (!safe(fs::path(key)))
                throw std::runtime_error("Unsafe archive entry in " + path.string());
            // Deterministic first-entry lookup; retain binary payloads verbatim.
            entries.try_emplace(key, reinterpret_cast<const char*>(data), size);
        }
    }
};
struct Cached {
    fs::file_time_type time;
    uintmax_t size;
    std::shared_ptr<Archive> archive;
};
std::mutex cacheMutex;
std::map<fs::path, Cached> cache;
size_t cacheBytes = 0;
std::shared_ptr<Archive> load(const fs::path& path) {
    const auto key = fs::weakly_canonical(path);
    const auto time = fs::last_write_time(key);
    const auto size = fs::file_size(key);
    std::lock_guard lock(cacheMutex);
    auto found = cache.find(key);
    if (found != cache.end() && found->second.time == time && found->second.size == size)
        return found->second.archive;
    auto archive = std::make_shared<Archive>(key);
    if (found != cache.end()) {
        cacheBytes -= found->second.archive->bytes;
        cache.erase(found);
    }
    // Bounded process cache; active readers retain their own shared ownership.
    if (cacheBytes + archive->bytes > 128 * 1024 * 1024 || cache.size() >= 128) {
        cache.clear();
        cacheBytes = 0;
    }
    cacheBytes += archive->bytes;
    cache.emplace(key, Cached{time, size, archive});
    return archive;
}
struct Located {
    fs::path physical;
    std::shared_ptr<Archive> archive;
    std::string entry;
};
Located locate(const fs::path& input) {
    const auto path = fs::weakly_canonical(input);
    if (regular(path))
        return {path, {}, {}};
    // Each ancestor can be a pack root. Prefer the most specific directory archive.
    for (auto root = path.parent_path(); !root.empty();) {
        std::error_code ec;
        if (fs::is_directory(root / "__brarchive", ec)) {
            auto relative = path.lexically_relative(root);
            for (auto directory = relative.parent_path(); !directory.empty() && directory != ".";
                 directory = directory.parent_path()) {
                auto archivePath = root / "__brarchive" / directory;
                archivePath += ".brarchive";
                if (!regular(archivePath))
                    continue;
                auto archive = load(archivePath);
                auto name = relative.lexically_relative(directory).generic_string();
                if (archive->entries.contains(name))
                    return {archivePath, archive, name};
            }
        }
        auto parent = root.parent_path();
        if (parent == root)
            break;
        root = parent;
    }
    return {};
}
} // namespace
std::string PackFiles::read(const fs::path& path) {
    auto file = locate(path);
    if (file.physical.empty())
        throw std::runtime_error("Cannot read " + path.string());
    if (!file.archive)
        return diskRead(file.physical);
    return std::string(file.archive->entries.at(file.entry));
}
bool PackFiles::exists(const fs::path& path) {
    return !locate(path).physical.empty();
}
bool PackFiles::archived(const fs::path& path) {
    return bool(locate(path).archive);
}
fs::path PackFiles::backingFile(const fs::path& path) {
    return locate(path).physical;
}
std::vector<fs::path> PackFiles::list(const fs::path& inputRoot, const fs::path& directory) {
    if (!safe(directory))
        throw std::runtime_error("Invalid pack directory");
    const auto root = fs::weakly_canonical(inputRoot);
    std::set<fs::path> result;
    std::error_code ec;
    for (fs::recursive_directory_iterator
             it(root / directory, fs::directory_options::skip_permission_denied, ec),
         end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (it->is_regular_file(ec))
            result.insert(it->path());
    }
    ec.clear();
    for (fs::recursive_directory_iterator
             it(root / "__brarchive", fs::directory_options::skip_permission_denied, ec),
         end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!it->is_regular_file(ec) || it->path().extension() != ".brarchive")
            continue;
        auto prefix = it->path().lexically_relative(root / "__brarchive");
        prefix.replace_extension();
        // Avoid decoding unrelated archives (models, sounds, etc.) when listing UI.
        const auto under = prefix.lexically_relative(directory), above = directory.lexically_relative(prefix);
        auto inside = [](const fs::path& p) { return !p.empty() && *p.begin() != ".."; };
        if (!inside(under) && !inside(above))
            continue;
        auto archive = load(it->path());
        for (const auto& [name, bytes] : archive->entries) {
            auto relative = prefix / name;
            if (inside(relative.lexically_relative(directory)))
                result.insert(root / relative);
        }
    }
    return {result.begin(), result.end()};
}
void PackFiles::clearCache() {
    std::lock_guard lock(cacheMutex);
    cache.clear();
    cacheBytes = 0;
}
} // namespace bedrock::jsonui
