#pragma once
#include "jsonuic/Compiler.hpp"
#include <filesystem>
#include <stdexcept>

namespace jsonuic {
struct ScopedImportPath {
    std::filesystem::path path, configuration;
};
struct WorkspaceJobs {
    std::filesystem::path configuration;
    unsigned jobs = 0;
};
// Settings come from the nearest config to the entry source, independently of imports.
inline WorkspaceJobs workspaceJobs(const std::filesystem::path& source,
                                   const std::function<std::string(const std::filesystem::path&)>& read) {
    namespace fs = std::filesystem;
    for (auto directory = fs::weakly_canonical(source).parent_path(); !directory.empty();) {
        const auto configuration = directory / "jsonui.config.json";
        if (fs::is_regular_file(configuration)) {
            const auto document = Json::parse(read(configuration));
            if (!document.is_object())
                throw std::runtime_error("jsonui.config.json must be an object");
            if (!document.contains("jobs"))
                return {configuration, 0};
            const auto& jobs = document["jobs"];
            if (!jobs.is_number_integer() || jobs < 0 || jobs > 256)
                throw std::runtime_error(
                    "jsonui.config.json jobs must be an integer between 0 and 256 (0 = automatic)");
            return {configuration, jobs.get<unsigned>()};
        }
        const auto parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = parent;
    }
    return {};
}
// Host path resolution shared by CLI, filters and editor. The compiler core is IO-free.
inline ScopedImportPath
scopedImportPath(const std::filesystem::path& importer, const std::string& specifier,
                 const std::function<std::string(const std::filesystem::path&)>& read) {
    namespace fs = std::filesystem;
    for (auto directory = importer.parent_path(); !directory.empty();) {
        const auto configuration = directory / "jsonui.config.json";
        if (fs::is_regular_file(configuration)) {
            const auto document = Json::parse(read(configuration));
            if (!document.is_object() || (document.contains("imports") && !document["imports"].is_object()))
                throw std::runtime_error("jsonui.config.json requires an imports object");
            const auto imports = document.value("imports", Json::object());
            std::string best;
            for (auto it = imports.begin(); it != imports.end(); ++it) {
                if (!it.key().starts_with('@') || it.key().ends_with('/') || it.key() == "@shared" ||
                    !it.value().is_string())
                    throw std::runtime_error(
                        "Import scopes must map @names (without trailing /) to directory strings");
                if (specifier.starts_with(it.key() + "/") && it.key().size() > best.size())
                    best = it.key();
            }
            if (!best.empty()) {
                const auto root =
                    fs::weakly_canonical(directory / document["imports"][best].get<std::string>());
                const auto target = fs::weakly_canonical(root / specifier.substr(best.size() + 1));
                const auto relative = target.lexically_relative(root);
                if (relative.empty() || *relative.begin() == "..")
                    throw std::runtime_error("Import escapes scope " + best);
                return {target, configuration};
            }
        }
        const auto parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = parent;
    }
    throw std::runtime_error("Unknown import scope: " + specifier + "; configure it in jsonui.config.json");
}
} // namespace jsonuic
