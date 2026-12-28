#include "jsonuic/ObjectFile.hpp"
#include "ObjectIncremental.hpp"
#include "ObjectSerialization.hpp"
#include <algorithm>

namespace jsonuic {
using namespace detail;
Json controlReferences(const Result& result);
void validateReferences(Result& result, const Json& references, const std::vector<Json>& catalogs);
namespace {
uint64_t checksum(std::string_view bytes) {
    uint64_t value = 14695981039346656037ULL;
    for (unsigned char byte : bytes) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return value;
}
} // namespace

bool ObjectFile::compatible() const {
    return data.is_object() && data.value("format", "") == "jsonuic.object" &&
           data.value("schema_version", 0) == 1 && data.value("compiler_version", "") == CompilerVersion;
}
std::vector<uint8_t> ObjectFile::encode() const {
    if (!compatible())
        throw std::runtime_error("Unsupported .jxo version");
    Json link = Json::object(), cache = Json::object();
    const std::set<std::string> cacheKeys = {"module",    "definitions",  "analysis",
                                             "fragments", "environments", "cache_sources"};
    for (const auto& [key, value] : data.items())
        (cacheKeys.contains(key) ? cache : link)[key] = value;
    Json metadata = Json::object();
    for (const auto* field : {"mappings", "symbols", "references"}) {
        metadata[field] = std::move(link["compiled"][field]);
        link["compiled"][field] = Json::array();
    }
    std::vector<uint8_t> bytes{'J', 'X', 'O', 1};
    auto append = [&](const Json& section) {
        const auto payload = Json::to_cbor(section);
        const auto hash = checksum({reinterpret_cast<const char*>(payload.data()), payload.size()});
        for (auto word : {uint64_t(payload.size()), hash})
            for (unsigned i = 0; i < 8; ++i)
                bytes.push_back(static_cast<uint8_t>(word >> (i * 8)));
        bytes.insert(bytes.end(), payload.begin(), payload.end());
    };
    append(link);
    if (encodedMetadata.empty())
        append(metadata);
    else
        bytes.insert(bytes.end(), encodedMetadata.begin(), encodedMetadata.end());
    if (encodedCache.empty())
        append(cache);
    else
        bytes.insert(bytes.end(), encodedCache.begin(), encodedCache.end());
    return bytes;
}
ObjectFile ObjectFile::decode(std::string_view bytes, bool withCache, bool withMetadata) {
    if (bytes.size() < 52 || bytes.substr(0, 4) != std::string_view("JXO\1", 4))
        throw std::runtime_error("Invalid .jxo container header");
    size_t offset = 4;
    auto section = [&](bool parse) {
        if (bytes.size() - offset < 16)
            throw std::runtime_error("Truncated .jxo section");
        auto word = [&] {
            uint64_t value = 0;
            for (unsigned i = 0; i < 8; ++i)
                value |= uint64_t(static_cast<unsigned char>(bytes[offset++])) << (i * 8);
            return value;
        };
        const auto size = word(), hash = word();
        if (size > bytes.size() - offset)
            throw std::runtime_error("Truncated .jxo payload");
        const auto payload = bytes.substr(offset, size);
        offset += size;
        if (checksum(payload) != hash)
            throw std::runtime_error("Corrupt .jxo checksum; recompile its sources");
        if (!parse)
            return Json::object();
        return Json::from_cbor(payload.begin(), payload.end());
    };
    ObjectFile object{section(true)};
    const auto metadataBegin = offset;
    const auto metadata = section(withMetadata);
    if (!withMetadata)
        object.encodedMetadata = bytes.substr(metadataBegin, offset - metadataBegin);
    const auto cacheBegin = offset;
    const auto cache = section(withCache);
    if (!withCache)
        object.encodedCache = bytes.substr(cacheBegin, offset - cacheBegin);
    if (offset != bytes.size())
        throw std::runtime_error("Trailing .jxo data");
    if (!object.compatible())
        throw std::runtime_error("Unsupported .jxo version; recompile its sources");
    auto relocatedMetadata = metadata;
    if (withMetadata && object.data.contains("metadata_source")) {
        const auto file = object.data.at("entry").get<std::string>();
        const auto current = object.data.at("sources").at(file).get<std::string>();
        relocateObjectMetadata(relocatedMetadata, file, object.data.at("metadata_source").get<std::string>(),
                               current);
        object.data["metadata_source"] = current;
    }
    for (const auto& [key, value] : relocatedMetadata.items())
        object.data["compiled"][key] = value;
    for (const auto& [key, value] : cache.items()) {
        if (object.data.contains(key))
            throw std::runtime_error("Duplicate .jxo section member");
        object.data[key] = value;
    }
    return object;
}
ObjectBuild Compiler::compileObject(const std::string& file, const std::string& text,
                                    const ObjectFile* previous) const {
    Context context;
    context.options = mOptions;
    context.incremental = true;
    ObjectBuild build;
    try {
        if (previous && previous->compatible() && previous->data.value("entry", "") == file) {
            context.previousPieces = previous->data.value("fragments", Json::object());
            context.previousEnvironments = previous->data.value("environments", Json::object());
            context.previousSources = previous->data.value("cache_sources", previous->data.at("sources"))
                                          .get<std::map<std::string, std::string>>();
        }
        if (mOptions.onStage)
            mOptions.onStage("Parse object pieces");
        auto module = context.load(file, text);
        context.result.verbose = module.verbose;
        auto document = std::move(module.document);
        module.document = Json::object();
        Json definitions = Json::array();
        for (auto it = document.begin(); it != document.end(); ++it)
            definitions.push_back({{"name", it.key()}, {"parsed", it.value()}});
        context.result.document = document;
        auto imports = controlReferences(context.result);
        std::set<std::string> localSymbols;
        const auto space = document.value("namespace", "");
        for (const auto& [key, value] : document.items())
            if (value.is_object()) {
                const auto name = key.substr(0, key.find('@'));
                localSymbols.insert(space.empty() ? name : space + "." + name);
            }
        for (auto it = imports.begin(); it != imports.end();)
            if (localSymbols.contains(it->at("name").get<std::string>()))
                it = imports.erase(it);
            else
                ++it;
        context.result.document = Json::object();
        auto exports = interfaceCatalog(document);
        build.object.data = {
            {"format", "jsonuic.object"},
            {"schema_version", 1},
            {"compiler_version", CompilerVersion},
            {"entry", file},
            {"sources", context.sources},
            {"cache_sources", context.sources},
            {"metadata_source", text},
            {"module", module},
            {"definitions", definitions},
            {"analysis", context.result},
            {"fragments", std::move(context.parsedPieces)},
            {"environments", std::move(context.parsedEnvironments)},
            {"incremental", {{"reused", context.reusedPieces}, {"rebuilt", context.rebuiltPieces}}}};
        build.object.data["import_edges"] = std::move(context.importEdges);
        build.object.data["imports"] = std::move(imports);
        build.object.data["exports"] = std::move(exports);
        module.document = document;
        if (mOptions.onStage)
            mOptions.onStage("Compile transport and optimize definitions");
        lower(context, module);
        emitLayouts(context, module);
        build.object.data["literal_guards"] = literalEditGuards(context, document, module, file, text);
        build.object.data["compiled"] = context.result;
    } catch (const Failure& error) {
        context.result.diagnostics.push_back({error.what(), error.span});
    } catch (const std::exception& error) {
        context.result.diagnostics.push_back({error.what(), {file, 0, 0}});
    }
    build.result = std::move(context.result);
    return build;
}
Result Compiler::linkObject(const ObjectFile& object, const std::vector<Json>& interfaces) const {
    Context context;
    context.options = mOptions;
    std::string file;
    try {
        if (!object.compatible())
            throw std::runtime_error("Unsupported .jxo version; recompile its sources");
        file = object.data.at("entry").get<std::string>();
        if (mOptions.onStage)
            mOptions.onStage("Reconstruct compiled definitions");
        context.result = object.data.at("compiled").get<Result>();
        if (!context.result.ok())
            throw std::runtime_error("Cannot link an object containing compile errors");
        if (mOptions.onStage)
            mOptions.onStage("Validate external symbols");
        auto catalogs = interfaces;
        catalogs.push_back(object.data.at("exports"));
        validateReferences(context.result, object.data.at("imports"), catalogs);
    } catch (const Failure& error) {
        context.result.diagnostics.push_back({error.what(), error.span});
    } catch (const std::exception& error) {
        context.result.diagnostics.push_back({error.what(), {file, 0, 0}});
    }
    if (!context.result.ok())
        context.result.artifacts.clear();
    return context.result;
}
std::vector<Result> Compiler::linkObjects(const std::vector<ObjectFile>& objects,
                                          const std::vector<Json>& interfaces) const {
    auto catalogs = interfaces;
    std::vector<Result> results(objects.size());
    std::set<std::string> definitions;
    try {
        for (const auto& object : objects) {
            if (!object.compatible())
                throw std::runtime_error("Unsupported .jxo version; recompile its sources");
            auto catalog = object.data.at("exports");
            for (const auto& symbol : catalog.at("symbols")) {
                const auto name = symbol.at("name").get<std::string>();
                if (!definitions.insert(name).second)
                    throw std::runtime_error("Duplicate linked control: " + name);
            }
            catalogs.push_back(std::move(catalog));
        }
        for (size_t i = 0; i < objects.size(); ++i)
            results[i] = linkObject(objects[i], catalogs);
    } catch (const std::exception& error) {
        if (results.empty())
            results.emplace_back();
        results.front().diagnostics.push_back({error.what(), {}});
    }
    return results;
}
Json interfaceCatalog(const Json& document) {
    if (!document.is_object())
        throw std::runtime_error("Interface source must be an object");
    const auto space = document.value("namespace", "");
    Json symbols = Json::array();
    for (auto it = document.begin(); it != document.end(); ++it) {
        if (!it.value().is_object() || it.key().starts_with('$') || it.key().starts_with("__jx_") ||
            it.key().find("__jx_template_") != std::string::npos)
            continue;
        const auto at = it.key().find('@');
        const auto name = it.key().substr(0, at);
        Json variables = Json::array(), properties = Json::array();
        for (auto field = it.value().begin(); field != it.value().end(); ++field) {
            if (field.key().starts_with('$'))
                variables.push_back(field.key());
            if (field.key() == "property_bag" && field.value().is_object())
                for (const auto& [property, value] : field.value().items())
                    properties.push_back(property);
        }
        symbols.push_back(
            {{"name", space.empty() ? name : space + "." + name},
             {"kind", "control"},
             {"bases", at == std::string::npos ? Json::array() : Json::array({it.key().substr(at + 1)})},
             {"variables", variables},
             {"properties", properties}});
    }
    return {{"format", "jsonuic.interface"}, {"schema_version", 1}, {"symbols", symbols}};
}
Json controlReferences(const Result& result) {
    Json references = Json::array();
    const auto space = result.document.value("namespace", "");
    std::set<std::pair<std::string, std::string>> reported;
    auto require = [&](const std::string& name, const std::string& path) {
        if (name.empty() || name.starts_with('$') || name.starts_with('('))
            return;
        const auto qualified =
            name.find('.') == std::string::npos && !space.empty() ? space + "." + name : name;
        if (!reported.emplace(qualified, path).second)
            return;
        SourceSpan source;
        for (const auto& mapping : result.mappings)
            if (mapping.pointer == path) {
                source = mapping.source;
                break;
            }
        references.push_back({{"name", qualified}, {"source", source}});
    };
    std::function<void(const Json&, const std::string&)> body;
    auto control = [&](const std::string& key, const Json& value, const std::string& path) {
        if (const auto at = key.find('@'); at != std::string::npos)
            require(key.substr(at + 1), path);
        body(value, path);
    };
    body = [&](const Json& value, const std::string& path) {
        if (!value.is_object())
            return;
        if (value.contains("grid_item_template") && value["grid_item_template"].is_string())
            require(value["grid_item_template"].get<std::string>(), path + "/grid_item_template");
        if (value.contains("factory") && value["factory"].is_object()) {
            const auto& factory = value["factory"];
            if (factory.contains("control_ids") && factory["control_ids"].is_object())
                for (const auto& [key, target] : factory["control_ids"].items())
                    if (target.is_string()) {
                        // Written as a control key: "@space.base" or "name@space.base".
                        const auto name = target.get<std::string>();
                        const auto at = name.find('@');
                        require(at == std::string::npos ? name : name.substr(at + 1),
                                path + "/factory/control_ids/" + pointerKey(key));
                    }
        }
        if (value.contains("controls") && value["controls"].is_array())
            for (size_t i = 0; i < value["controls"].size(); ++i) {
                const auto& entry = value["controls"][i];
                if (entry.is_object())
                    for (const auto& [key, child] : entry.items())
                        control(key, child, path + "/controls/" + std::to_string(i) + "/" + pointerKey(key));
            }
    };
    for (const auto& [key, value] : result.document.items())
        if (value.is_object())
            control(key, value, "/" + pointerKey(key));
    return references;
}
std::set<std::string> catalogSymbols(const std::vector<Json>& catalogs) {
    std::set<std::string> declared;
    for (const auto& catalog : catalogs) {
        if (!catalog.is_object() || catalog.value("format", "") != "jsonuic.interface" ||
            catalog.value("schema_version", 0) != 1 || !catalog.at("symbols").is_array())
            throw std::runtime_error("Unsupported .jxi catalog");
        for (const auto& symbol : catalog.at("symbols")) {
            if (symbol.at("kind") != "control")
                throw std::runtime_error("Unsupported .jxi symbol kind");
            const auto name = symbol.at("name").get<std::string>();
            if (name.empty())
                throw std::runtime_error("Empty .jxi symbol name");
            declared.insert(name);
        }
    }
    return declared;
}
void validateReferences(Result& result, const Json& references, const std::vector<Json>& catalogs) {
    auto declared = catalogSymbols(catalogs);
    const auto space = result.document.value("namespace", "");
    for (auto it = result.document.begin(); it != result.document.end(); ++it)
        if (it.value().is_object()) {
            const auto name = it.key().substr(0, it.key().find('@'));
            declared.insert(space.empty() ? name : space + "." + name);
        }
    for (const auto& reference : references) {
        const auto name = reference.at("name").get<std::string>();
        if (!declared.contains(name))
            result.diagnostics.push_back(
                {"Unresolved external control '" + name + "'; supply its .jxo or a .jxi using --reference",
                 reference.at("source").get<SourceSpan>()});
    }
}
void validateInterfaces(Result& result, const std::vector<Json>& catalogs) {
    validateReferences(result, controlReferences(result), catalogs);
}
} // namespace jsonuic
