#pragma once
#include "jsonuic/Compiler.hpp"
#include <string_view>

namespace jsonuic {
// A versioned container of parsed definitions, semantic context and incremental fragments.
// Compiled definitions are separate from parse caches, so linking skips cache reconstruction.
struct ObjectFile {
    Json data = Json::object();
    // Unchanged sections remain encoded during guarded edits and normal linking.
    std::string encodedMetadata, encodedCache;
    bool tryUpdateLiterals(const std::string& sourceId, const std::string& text, const Options& options = {});
    bool compatible() const;
    std::vector<uint8_t> encode() const;
    static ObjectFile decode(std::string_view bytes, bool withCache = true, bool withMetadata = true);
};
struct ObjectBuild {
    ObjectFile object;
    Result result;
};
Json interfaceCatalog(const Json& document);
void validateInterfaces(Result& result, const std::vector<Json>& catalogs);
} // namespace jsonuic
