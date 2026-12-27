#pragma once
#include "jsonuic/ImportPaths.hpp"
#include "jsonuic/PackFiles.hpp"
#include <iostream>

namespace jsonuic::cli {
inline unsigned threads(const std::string& value) {
    if (value.empty() || value.size() > 3 || value.find_first_not_of("0123456789") != std::string::npos ||
        std::stoul(value) > 256)
        throw std::runtime_error("--threads must be between 0 and 256 (0 = automatic)");
    return static_cast<unsigned>(std::stoul(value));
}

inline ScopedImportPath resolvePath(const std::filesystem::path& importer, const std::string& specifier,
                                    const std::filesystem::path& shared) {
    namespace fs = std::filesystem;
    if (specifier.starts_with("@shared/")) {
        if (shared.empty())
            throw std::runtime_error("@shared paths require --shared DIRECTORY");
        const auto path = fs::weakly_canonical(shared / specifier.substr(8));
        const auto relative = path.lexically_relative(shared);
        if (relative.empty() || *relative.begin() == "..")
            throw std::runtime_error("Path escapes shared directory");
        return {path, {}};
    }
    if (specifier.starts_with('@'))
        return scopedImportPath(importer, specifier, [](const fs::path& p) { return PackFiles::read(p); });
    return {fs::weakly_canonical(importer.parent_path() / specifier), {}};
}

inline bool diagnostics(const Result& result) {
    const auto print = [](const Diagnostic& d, const char* prefix) {
        std::cerr << d.source.file << ':' << d.source.begin << ':' << d.source.end << ": " << prefix
                  << d.message << '\n';
    };
    for (const auto& error : result.diagnostics)
        print(error, "");
    for (const auto& hint : result.hints)
        print(hint, "hint: ");
    return result.ok();
}

// Keep the native document and artifacts serialized so hosts retain float literals.
inline Json plan(const Result& result, std::string document, Json statistics, int indent, bool verbose,
                 unsigned workers) {
    statistics["output_bytes"] = document.size() + 1;
    statistics["jobs"] = workers;
    Json bundle = {{"language_version", result.languageVersion},
                   {"compiler_version", CompilerVersion},
                   {"verbose", verbose || result.verbose},
                   {"document", std::move(document)},
                   {"statistics", std::move(statistics)},
                   {"dependencies", result.dependencies},
                   {"artifacts", Json::array()}};
    for (const auto& artifact : result.artifacts)
        bundle["artifacts"].push_back({{"path", artifact.path},
                                       {"source", artifact.source.file},
                                       {"content", artifact.content.dump(indent)}});
    return bundle;
}
} // namespace jsonuic::cli
