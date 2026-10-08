#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace bedrock::jsonui {
// Host IO only; the compiler core remains independent of filesystem/archive access.
// Logical pack paths map to __brarchive/<directory>.brarchive entries. Loose files win.
class PackFiles {
public:
    static std::string read(const std::filesystem::path& path);
    static bool exists(const std::filesystem::path& path);
    static bool archived(const std::filesystem::path& path);
    // Physical file for timestamps/watchers, or empty when absent.
    static std::filesystem::path backingFile(const std::filesystem::path& path);
    // Logical paths, including loose files and safe archive entries. Throws on bad archives.
    static std::vector<std::filesystem::path> list(const std::filesystem::path& pack,
                                                   const std::filesystem::path& directory);
    static void clearCache();
};
} // namespace bedrock::jsonui
