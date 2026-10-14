#include "Internal.hpp"
namespace jsonuic::detail {
std::string nativeMember(const std::string& name) {
    if (name.find_first_of(".[") == std::string::npos)
        return name;
    std::string result = "__jx_member";
    size_t begin = 0;
    while (begin < name.size()) {
        auto end = name.find('.', begin);
        if (end == std::string::npos)
            end = name.size();
        const auto part = name.substr(begin, end - begin);
        std::string safe;
        for (char ch : part)
            safe += ch == '[' ? "_open_" : ch == ']' ? "_close_" : std::string(1, ch);
        result += "_" + std::to_string(part.size()) + "_" + safe;
        begin = end + 1;
    }
    return result;
}
std::string pointerKey(std::string s) {
    if (s.find_first_of("~/") == std::string::npos)
        return s;
    std::string result;
    result.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '~')
            result += "~0";
        else if (c == '/')
            result += "~1";
        else
            result += c;
    }
    return result;
}
Json spanJson(const SourceSpan& span) {
    return {{"file", span.file}, {"begin", span.begin}, {"end", span.end}};
}
SourceSpan getSpan(const Json& value) {
    return {value.at("file"), value.at("begin"), value.at("end")};
}
} // namespace jsonuic::detail
namespace jsonuic {
using namespace detail;
Compiler::Compiler(Options options) : mOptions(std::move(options)) {}
Result Compiler::compileText(const std::string& file, const std::string& text) const {
    Context context;
    context.options = mOptions;
    try {
        if (mOptions.onStage)
            mOptions.onStage("Parse and allocate");
        auto module = context.load(file, text);
        context.result.verbose = module.verbose;
        if (mOptions.onStage)
            mOptions.onStage("Lower transport and bindings");
        lower(context, module);
        if (mOptions.onStage)
            mOptions.onStage("Emit layouts");
        emitLayouts(context, module);
    } catch (const Failure& e) {
        context.result.diagnostics.push_back({e.what(), e.span});
    } catch (const std::exception& e) {
        context.result.diagnostics.push_back({e.what(), {file, 0, 0}});
    }
    if (!context.result.ok())
        context.result.artifacts.clear();
    return context.result;
}
Json Result::metadata() const {
    Json output = {{"schema_version", 1},
                   {"language_version", languageVersion},
                   {"compiler_version", CompilerVersion},
                   {"dependencies", dependencies},
                   {"symbols", Json::array()},
                   {"references", Json::array()},
                   {"mappings", Json::array()},
                   {"artifacts", Json::array()},
                   {"hints", Json::array()}};
    for (const auto& hint : hints)
        output["hints"].push_back({{"message", hint.message}, {"source", spanJson(hint.source)}});
    for (auto& s : symbols)
        output["symbols"].push_back(
            {{"name", s.name}, {"kind", s.kind}, {"detail", s.detail}, {"source", spanJson(s.source)}});
    for (auto& r : references)
        output["references"].push_back(
            {{"source", spanJson(r.source)}, {"definition", spanJson(r.definition)}});
    for (auto& m : mappings)
        output["mappings"].push_back({{"pointer", m.pointer},
                                      {"source", spanJson(m.source)},
                                      {"instance", m.instance},
                                      {"member", m.member}});
    for (const auto& artifact : artifacts)
        output["artifacts"].push_back(
            {{"path", artifact.path}, {"content", artifact.content}, {"source", spanJson(artifact.source)}});
    return output;
}
Json Result::statistics() const {
    size_t definitions = 0, controls = 0, bindings = 0, templates = 0;
    Json bindingTypes = Json::object();
    std::function<void(const Json&, bool)> visit = [&](const Json& node, bool control) {
        if (node.is_object()) {
            if (control && !node.contains("anim_type"))
                ++controls;
            if (node.contains("bindings") && node["bindings"].is_array()) {
                bindings += node["bindings"].size();
                for (const auto& binding : node["bindings"]) {
                    const auto kind = binding.is_object() && binding.contains("binding_type") &&
                                              binding["binding_type"].is_string()
                                          ? binding["binding_type"].get<std::string>()
                                          : "default";
                    bindingTypes[kind] = bindingTypes.value(kind, size_t{0}) + 1;
                }
            }
            for (auto it = node.begin(); it != node.end(); ++it) {
                if (it.key() == "controls" && it.value().is_array()) {
                    for (const auto& entry : it.value())
                        if (entry.is_object())
                            for (const auto& child : entry)
                                visit(child, true);
                } else
                    visit(it.value(), false);
            }
        } else if (node.is_array())
            for (const auto& child : node)
                visit(child, false);
    };
    for (auto it = document.begin(); it != document.end(); ++it)
        if (it.value().is_object()) {
            ++definitions;
            if (it.key().find("__jx_template_") != std::string::npos)
                ++templates;
            visit(it.value(), true);
        }
    return {{"definitions", definitions},
            {"controls", controls},
            {"bindings", bindings},
            {"binding_types", bindingTypes},
            {"template_specializations", templates},
            {"optimization", optimizationStatistics}};
}
} // namespace jsonuic
