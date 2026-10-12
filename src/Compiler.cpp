#include "Internal.hpp"
namespace bedrock::jsonui::detail {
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
    std::string result;
    for (char c : s)
        result += c == '~' ? "~0" : c == '/' ? "~1" : std::string(1, c);
    return result;
}
Json spanJson(const SourceSpan& span) {
    return {{"file", span.file}, {"begin", span.begin}, {"end", span.end}};
}
SourceSpan getSpan(const Json& value) {
    return {value.at("file"), value.at("begin"), value.at("end")};
}
} // namespace bedrock::jsonui::detail
namespace bedrock::jsonui {
using namespace detail;
Compiler::Compiler(Options options) : mOptions(std::move(options)) {}
Result Compiler::compileText(const std::string& file, const std::string& text) const {
    Context context;
    context.options = mOptions;
    try {
        auto module = context.load(file, text);
        lower(context, module);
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
} // namespace bedrock::jsonui
