#pragma once
#include "BedrockJsonUI/Compiler.hpp"
#include <filesystem>
#include <stdexcept>

namespace bedrock::jsonui {
struct ScopedImportPath {
    std::filesystem::path path, configuration;
};
// Host path resolution shared by CLI, filters and editor. The compiler core is IO-free.
inline ScopedImportPath scopedImportPath(const std::filesystem::path& importer,
                                        const std::string& specifier,
                                        const std::function<std::string(const std::filesystem::path&)>& read) {
    namespace fs = std::filesystem;
    for (auto directory = importer.parent_path(); !directory.empty();) {
        const auto configuration = directory / "jsonui.config.json";
        if (fs::is_regular_file(configuration)) {
            const auto document = Json::parse(read(configuration));
            if (!document.is_object() || !document.contains("imports") || !document["imports"].is_object())
                throw std::runtime_error("jsonui.config.json requires an imports object");
            std::string best;
            for (auto it = document["imports"].begin(); it != document["imports"].end(); ++it) {
                if (!it.key().starts_with('@') || it.key().ends_with('/') || it.key() == "@shared" || !it.value().is_string())
                    throw std::runtime_error("Import scopes must map @names (without trailing /) to directory strings");
                if (specifier.starts_with(it.key() + "/") && it.key().size() > best.size()) best = it.key();
            }
            if (!best.empty()) {
                const auto root = fs::weakly_canonical(directory / document["imports"][best].get<std::string>());
                const auto target = fs::weakly_canonical(root / specifier.substr(best.size() + 1));
                const auto relative = target.lexically_relative(root);
                if (relative.empty() || *relative.begin() == "..") throw std::runtime_error("Import escapes scope " + best);
                return {target, configuration};
            }
        }
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    throw std::runtime_error("Unknown import scope: " + specifier + "; configure it in jsonui.config.json");
}
} // namespace bedrock::jsonui
