#include "ObjectIncremental.hpp"
#include "jsonuic/ObjectFile.hpp"
#include <algorithm>
#include <limits>

namespace jsonuic::detail {
namespace {
bool within(const std::string& path, const std::string& parent) {
    return path == parent || path.starts_with(parent + "/");
}
bool literal(const Json& value, const Json& names) {
    if (!(value.is_string() || value.is_number() || value.is_boolean()))
        return false;
    if (!value.is_string())
        return true;
    const auto& text = value.get_ref<const std::string&>();
    // Native properties/variables and template escape references are optimizer dependencies.
    if (text.find_first_of("#$") != std::string::npos)
        return false;
    for (const auto& name : names)
        if (!name.get_ref<const std::string&>().empty() &&
            text.find(name.get_ref<const std::string&>()) != std::string::npos)
            return false;
    return true;
}
class Positions {
    const std::vector<Token> oldTokens, newTokens;
    size_t oldSize, newSize;

public:
    Positions(const std::string& file, const std::string& before, const std::string& after)
        : oldTokens(lex(file, before)), newTokens(lex(file, after)), oldSize(before.size()),
          newSize(after.size()) {
        if (oldTokens.size() != newTokens.size())
            throw std::runtime_error("Token structure changed");
    }
    const auto& before() const {
        return oldTokens;
    }
    const auto& after() const {
        return newTokens;
    }
    size_t offset(size_t position, bool end) const {
        if (position > oldSize)
            throw std::runtime_error("Invalid source offset");
        auto it = std::upper_bound(oldTokens.begin(), oldTokens.end(), position,
                                   [](size_t p, const Token& t) { return p < t.span.begin; });
        size_t index = it == oldTokens.begin() ? 0 : static_cast<size_t>(it - oldTokens.begin() - 1);
        if (end && index && oldTokens[index - 1].span.end == position)
            --index;
        const auto& old = oldTokens[index];
        const auto& next = newTokens[index];
        if (position == old.span.begin)
            return next.span.begin;
        if (position == old.span.end)
            return next.span.end;
        if (position > old.span.begin && position < old.span.end) {
            if (old.text != next.text)
                throw std::runtime_error("Source location inside an edited literal");
            return next.span.begin + position - old.span.begin;
        }
        if (position == oldSize)
            return newSize;
        throw std::runtime_error("Source location inside changed trivia");
    }
    void span(Json& span, const std::string& file) const {
        if (span.at("file") != file)
            return;
        const auto begin = span.at("begin").get<size_t>(), end = span.at("end").get<size_t>();
        span["begin"] = offset(begin, false);
        span["end"] = begin == end ? span["begin"] : Json(offset(end, true));
    }
    void metadata(Json& value, const std::string& file) const {
        for (const auto* key : {"mappings", "symbols", "diagnostics", "hints", "artifacts"})
            if (value.contains(key))
                for (auto& item : value[key])
                    span(item.at("source"), file);
        if (value.contains("references"))
            for (auto& reference : value["references"]) {
                span(reference.at("source"), file);
                span(reference.at("definition"), file);
            }
    }
};
} // namespace

Json literalEditGuards(const Context& context, const Json& parsed, const Module& module,
                       const std::string& file, const std::string& source) {
    Json names = Json::array();
    for (const auto& [key, value] : parsed.items())
        if (value.is_object())
            names.push_back(key.substr(0, key.find('@')));
    for (const auto& [key, value] : module.document.items())
        if (value.is_object())
            names.push_back(key.substr(0, key.find('@')));
    std::map<std::string, SourceSpan> mappings;
    std::map<std::pair<size_t, size_t>, size_t> sourceUses;
    for (const auto& mapping : context.result.mappings)
        if (mapping.source.file == file) {
            mappings[mapping.pointer] = mapping.source;
            ++sourceUses[{mapping.source.begin, mapping.source.end}];
        }
    Json sites = Json::array();
    const std::set<std::string> properties = {"text",   "texture", "size",       "offset",
                                              "color",  "alpha",   "font_scale", "font_size",
                                              "shadow", "uv",      "uv_size"};
    std::function<void(const Json&, const std::string&)> collectLiteral;
    collectLiteral = [&](const Json& value, const std::string& path) {
        if (value.is_array()) {
            for (size_t i = 0; i < value.size(); ++i)
                collectLiteral(value[i], path + "/" + std::to_string(i));
            return;
        }
        if (!literal(value, names) || !mappings.contains(path))
            return;
        for (const auto& observed : context.observedTrees)
            if (within(path, observed))
                return;
        const auto pointer = Json::json_pointer(path);
        if (!context.result.document.contains(pointer) ||
            context.result.document.at(pointer).dump() != value.dump())
            return;
        const auto& span = mappings.at(path);
        if (sourceUses[{span.begin, span.end}] != 1)
            return;
        if (span.end > source.size() || span.begin >= span.end)
            return;
        auto authored = Json::parse(source.substr(span.begin, span.end - span.begin), nullptr, false);
        if (authored.is_discarded() || authored.dump() != value.dump())
            return;
        sites.push_back({{"path", path}, {"begin", span.begin}, {"end", span.end}, {"value", value}});
    };
    std::function<void(const Json&, const std::string&)> control = [&](const Json& value,
                                                                       const std::string& path) {
        if (!value.is_object() || path.find("__jx") != std::string::npos)
            return;
        for (const auto& property : properties)
            if (value.contains(property))
                collectLiteral(value[property], path + "/" + property);
        if (value.contains("controls") && value["controls"].is_array())
            for (size_t i = 0; i < value["controls"].size(); ++i)
                if (value["controls"][i].is_object())
                    for (const auto& [name, child] : value["controls"][i].items())
                        control(child, path + "/controls/" + std::to_string(i) + "/" + pointerKey(name));
    };
    for (const auto& [name, body] : parsed.items())
        control(body, "/" + pointerKey(name));
    // A source literal expanded into multiple controls requires fan-out tracking;
    // leave those sites to ordinary compilation until that dependency is explicit.
    std::map<std::pair<size_t, size_t>, size_t> counts;
    for (const auto& site : sites)
        ++counts[{site["begin"].get<size_t>(), site["end"].get<size_t>()}];
    for (auto it = sites.begin(); it != sites.end();)
        if (counts[{it->at("begin").get<size_t>(), it->at("end").get<size_t>()}] != 1)
            it = sites.erase(it);
        else
            ++it;
    return {{"sites", sites}, {"small_trees", context.smallTrees}, {"names", names}};
}
void relocateObjectMetadata(Json& metadata, const std::string& file, const std::string& before,
                            const std::string& after) {
    if (before != after)
        Positions(file, before, after).metadata(metadata, file);
}
} // namespace jsonuic::detail

namespace jsonuic {
bool ObjectFile::tryUpdateLiterals(const std::string& file, const std::string& text, const Options& options) {
    using namespace detail;
    try {
        if (!compatible() || data.value("entry", "") != file || !data.contains("literal_guards"))
            return false;
        const auto& sources = data.at("sources");
        const auto& oldSource = sources.at(file).get_ref<const std::string&>();
        for (const auto& edge : data.at("import_edges")) {
            if (!options.resolveImport)
                return false;
            const auto source = options.resolveImport(edge.at("importer").get<std::string>(),
                                                      edge.at("specifier").get<std::string>());
            if (edge.at("resolved") != source.id || !sources.contains(source.id) ||
                sources.at(source.id) != source.text)
                return false;
        }
        Positions positions(file, oldSource, text);
        const auto& guards = data.at("literal_guards");
        std::map<std::pair<size_t, size_t>, size_t> sites;
        for (size_t i = 0; i < guards.at("sites").size(); ++i) {
            const auto& site = guards["sites"][i];
            sites[{site.at("begin").get<size_t>(), site.at("end").get<size_t>()}] = i;
        }
        std::map<size_t, Json> updates;
        std::map<std::string, int64_t> sizeChanges;
        for (size_t i = 0; i < positions.before().size(); ++i) {
            const auto& before = positions.before()[i];
            const auto& after = positions.after()[i];
            if (before.text == after.text)
                continue;
            const auto found = sites.find({before.span.begin, before.span.end});
            if (found == sites.end())
                return false;
            const auto& site = guards["sites"][found->second];
            auto value = Json::parse(after.text, nullptr, false);
            if (value.is_discarded() || !literal(value, guards.at("names")) ||
                value.type() != site.at("value").type())
                return false;
            const auto path = site.at("path").get<std::string>();
            const auto difference = static_cast<int64_t>(value.dump().size()) -
                                    static_cast<int64_t>(site.at("value").dump().size());
            for (const auto& [tree, size] : guards.at("small_trees").items())
                if (within(path, tree))
                    sizeChanges[tree] += difference;
            updates[found->second] = std::move(value);
        }
        for (const auto& [tree, change] : sizeChanges)
            if (guards["small_trees"][tree].get<int64_t>() + change >= 300)
                return false;
        // Validate source relocation before changing any data. Compiled metadata is
        // separate from authored document values; never rewrite user-shaped spans.
        auto compiled = data.at("compiled");
        positions.metadata(compiled, file);
        auto imports = data.at("imports");
        for (auto& reference : imports)
            positions.span(reference.at("source"), file);
        auto nextGuards = guards;
        for (size_t i = 0; i < nextGuards["sites"].size(); ++i) {
            auto& site = nextGuards["sites"][i];
            site["begin"] = positions.offset(site["begin"].get<size_t>(), false);
            site["end"] = positions.offset(site["end"].get<size_t>(), true);
            if (updates.contains(i)) {
                compiled["document"].at(Json::json_pointer(site.at("path").get<std::string>())) =
                    updates.at(i);
                site["value"] = updates.at(i);
            }
        }
        for (const auto& [tree, change] : sizeChanges)
            nextGuards["small_trees"][tree] = guards["small_trees"][tree].get<int64_t>() + change;
        if (options.onStage)
            options.onStage("Reuse optimization state; update literal properties");
        data["compiled"] = std::move(compiled);
        data["imports"] = std::move(imports);
        data["literal_guards"] = std::move(nextGuards);
        data["sources"][file] = text;
        if (encodedMetadata.empty())
            data["metadata_source"] = text;
        data["incremental"] = {
            {"mode", "literal"}, {"updated", updates.size()}, {"optimization_reused", true}};
        return true;
    } catch (const std::exception&) {
        return false;
    }
}
} // namespace jsonuic
