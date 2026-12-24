#pragma once
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace jsonuic {
using Json = nlohmann::ordered_json;
inline constexpr int LanguageVersion = 10;
inline constexpr const char* CompilerVersion = "0.1.0-alpha.58";
struct SourceSpan {
    std::string file;
    size_t begin = 0, end = 0; // UTF-8 byte offsets; end is exclusive.
};
struct Diagnostic {
    std::string message;
    SourceSpan source;
};
struct Symbol {
    std::string name, kind, detail;
    SourceSpan source;
};
struct Reference {
    SourceSpan source, definition;
};
struct SourceMapping {
    std::string pointer; // RFC 6901 pointer into compiled JSON.
    SourceSpan source;
    std::string instance, member;
};
struct Artifact {
    std::string path; // Authored destination; interpreted by the host, never written by the library.
    Json content;
    SourceSpan source;
};
struct Result {
    bool verbose = false; // Entry-module logging preference; hosts may explicitly enable verbose output.
    int languageVersion = 0; // Declared entry-module version; zero until a valid header is parsed.
    Json document = Json::object();
    Json layout = Json::object();
    std::vector<Diagnostic> diagnostics;
    std::vector<Diagnostic> hints; // Non-blocking authoring advice, separate from compilation errors.
    std::vector<Symbol> symbols;
    std::vector<Reference> references;
    std::vector<SourceMapping> mappings;
    std::vector<std::string> dependencies;
    std::vector<Artifact> artifacts;
    Json optimizationStatistics = Json::object();
    bool ok() const {
        return diagnostics.empty();
    }
    Json metadata() const;
    Json statistics() const;
};
struct Source {
    std::string id, text;
};
struct Options {
    // The host resolves relative paths, aliases and unsaved buffers. The core performs no IO.
    std::function<Source(const std::string& importer, const std::string& specifier)> resolveImport;
    // Optional host progress observer. The library never prints to stdout/stderr.
    std::function<void(const std::string& stage)> onStage;
    // Optional balanced detail scopes. Repeated/nested scopes are aggregated by the host.
    std::function<void(const char* name, bool entering)> onProfile;
    // 0 selects up to four hardware threads; 1 disables worker threads.
    unsigned workerCount = 0;
};
struct ObjectFile;
struct ObjectBuild;
class Compiler {
public:
    explicit Compiler(Options options = {});
    Result compileText(const std::string& sourceId, const std::string& text) const;
    ObjectBuild compileObject(const std::string& sourceId, const std::string& text,
                              const ObjectFile* previous = nullptr) const;
    std::vector<Result> linkObjects(const std::vector<ObjectFile>& objects,
                                    const std::vector<Json>& interfaces = {}) const;
    Result linkObject(const ObjectFile& object, const std::vector<Json>& interfaces = {}) const;

private:
    Options mOptions;
};
} // namespace jsonuic
