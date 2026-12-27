#include "StaticMath.hpp"
#include "Internal.hpp"
#include "ObjectSerialization.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <utility>

namespace jsonuic::detail {
namespace {
bool validIdentifier(const std::string& value) {
    const auto letter = [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
    };
    return !value.empty() && letter(value.front()) &&
           std::all_of(value.begin() + 1, value.end(),
                       [&](unsigned char ch) { return letter(ch) || (ch >= '0' && ch <= '9'); });
}
bool builtinType(const std::string& name) {
    static const std::set<std::string> names{"Radix", "Boolean", "Array", "Integer", "Control", "Type",
                                             "String", "ItemSlot", "Instance", "ConstantString",
                                             "ResizableString", "ResizableArray", "Variant"};
    return names.contains(name);
}
bool mathToken(const std::string& text) {
    static const std::set<std::string> names{"!rand", "!sin", "!cos", "!round", "!min", "!max", "!find"};
    return names.contains(text);
}
// The game turns the result of a string + or - into a token again: text that starts like a number
// becomes that number, whatever follows it, and these starts and words become something else too.
bool keptAsText(const std::string& text) {
    static const std::regex number(R"([ \t\n\v\f\r]*[+-]?([0-9]|\.[0-9]|inf|nan))", std::regex::icase);
    static const std::regex word("and|or|not|true|false", std::regex::icase);
    if (text.empty())
        return true;
    const bool quoted = text.size() > 1 && (text.front() == '"' || text.front() == '\'') &&
                        text.front() == text.back();
    return !quoted && std::string_view("#*+-/<=>").find(text.front()) == std::string_view::npos &&
           !std::regex_match(text, word) &&
           !std::regex_search(text, number, std::regex_constants::match_continuous);
}
int64_t characters(const std::string& text) {
    return std::count_if(text.begin(), text.end(), [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
}
bool packetInfoToken(const std::string& text) {
    return text == "!length" || text == "!byte_length" || text == "!max_length" || text == "!heap_size";
}
} // namespace
class Parser {
public:
    Parser(Context& context, const std::string& file, const std::string& text);
    Module parse();

private:
    Context& c;
    std::vector<Token> tokens;
    size_t position = 0;
    std::string sourceText;
    Module module;
    std::map<std::string, int64_t> constants;
    std::vector<std::string> structureOrder;
    std::map<std::string, Json> iterations;
    Json reflect(const std::string& name, const SourceSpan& span);
    const Json* staticVariable(const std::string& name) const;
    bool staticLength() const;
    int64_t length();
    uint64_t iterationKey = 0;
    std::map<size_t, uint64_t> randomSites;
    Json staticExpression(size_t depth = 0, std::string* enumType = nullptr, int minimum = 0);
    Json mathCall(size_t depth);
    Json staticValue(size_t depth = 0, std::string* enumType = nullptr);
    std::map<std::string, std::string> iterationEnums;
    Token memberName();
    struct Range {
        int64_t start, step, count;
    };
    Range parseRange();
    bool declared(const std::string& name) const;
    void forLoop(Json& output, const std::string& path, size_t depth);
    void objectMembers(Json& result, const std::string& path, size_t depth);
    size_t loopDepth = 0;
    size_t expandedValues = 0;
    size_t documentStart = 0;
    bool environmentReady = false;
    size_t templateArgumentDepth = 0;
    struct TemplateParameter : Token {
        std::string kind;
        int64_t radix = 0;
        std::string structure; // Instance<S>
    };
    struct TemplateArgument {
        std::string kind;
        Json value;
    };
    std::map<std::string, TemplateArgument> templateArguments;
    TemplateArgument templateArgument(const TemplateParameter& parameter, const std::string& text,
                                      const SourceSpan& source);
    Token useType();
    struct ControlTemplate {
        std::string key;
        std::vector<TemplateParameter> parameters;
        std::map<std::string, int64_t> constants;
        size_t body = 0, end = 0;
        SourceSpan source;
        SourceSpan keySource;
        std::vector<size_t> requirements; // !requires token positions above the template.
    };
    std::map<std::string, ControlTemplate> templates;
    std::map<std::string, TemplateSignature> importedTemplates;
    Json pendingInstanceArguments = Json::array();
    bool requirementActive = false, assertionActive = false;
    std::vector<size_t> pendingTemplateRequirements;
    Json condition(const std::string& directive);
    Json conditionAt(size_t at);
    size_t skipDirective(size_t at) const;
    static std::string instanceVariable(const std::string& parameter) {
        return "$jx_instance_" + parameter;
    }
    static bool instanceOnly(const std::vector<TemplateParameter>& parameters) {
        return !parameters.empty() && std::all_of(parameters.begin(), parameters.end(),
                                                  [](const auto& p) { return p.kind == "Instance"; });
    }
    std::string importedInstantiation(const std::string& key, size_t at, const std::string& qualified,
                                      const TemplateSignature& signature, const std::string& argumentsText,
                                      size_t argumentsBegin, const SourceSpan& source);
    std::map<size_t, size_t> templateEnds;
    std::map<std::string, SourceSpan> parameterSources;
    std::map<std::string, std::string> specializations;
    std::set<std::string> specializing;
    Json generatedTemplates = Json::object();
    std::string currentNamespace;
    std::map<std::string, std::vector<SourceSpan>> arrayDeclarations;
    std::vector<std::pair<std::string, SourceSpan>> arrayReferences;
    size_t indexDepth = 0;
    std::optional<Token> transformParameter;
    bool transformActive = false;
    std::vector<std::pair<SourceSpan, std::string>> transformReferences;
    void languageHeader();
    void expandDefinitions();
    void usingAlias(bool exported);
    Token typeIdentifier();
    void requireVersion(int minimum, const std::string& feature, const SourceSpan& source) const;
    bool simpleInteger(size_t begin, size_t end) const;
    struct SelectionGroup {
        Token type;
        SourceSpan source;
        std::string pack;
        std::map<int64_t, std::string> controls;
    };
    std::map<std::string, SelectionGroup> selectionGroups;
    void selectionGroup();
    Json insertControl(const std::string& path);
    std::string controlTemplate(const SelectionGroup* group = nullptr);
    void discoverTemplates();
    std::string specializeKey(std::string key, const SourceSpan& source);
    std::string specialize(const std::string& name, const std::vector<TemplateArgument>& arguments,
                           const SourceSpan& source);
    const Token& peek() const {
        return tokens.at(position);
    }
    Token take() {
        return tokens.at(position++);
    }
    bool accept(const std::string& text) {
        if (peek().text != text)
            return false;
        ++position;
        return true;
    }
    Token expect(const std::string& text) {
        if (peek().text != text)
            fail("Expected '" + text + "'");
        return take();
    }
    [[noreturn]] void fail(const std::string& message) const {
        throw Failure(message, peek().span);
    }
    Token identifier();
    Json staticPath(const Json& base, const SourceSpan& source, size_t depth, bool* projected = nullptr,
                    bool* absent = nullptr);
    size_t lookupAt = std::string::npos; // Where a static path stops for its runtime index.
    std::optional<size_t> runtimeIndex(size_t at) const;
    bool runtimeLookup() const;
    Json lookup();
    Token constantToken();
    Token instanceName(bool indexed = false);
    std::string string();
    int64_t integer();
    int64_t typeInteger();
    std::vector<Field> fieldType(const std::string& name, const SourceSpan& source, Structure& owner,
                                 size_t depth = 0);
    void structure(bool exported);
    Json transformSelf();
    void validateTransforms(const Structure& structure);
    void constant(bool exported);
    void importData();
    void enumeration(bool exported);
    void compilerOptions();
    void emitLayout();
    Json value(const std::string& path, size_t depth = 0);
    Json valueUncached(const std::string& path, size_t depth);
    Json reference();
    Json packetInfo();
    Json localReference();
    Json slotMetadata();
    Json rangedUse(const std::string& path, size_t firstIndex);
    std::string alias(bool ranged = false, int64_t index = 0);
    Json expression(int minimum = 0, size_t depth = 0);
    Json allocationExpression(int minimum = 0, size_t depth = 0);
};
Module Context::load(const std::string& file, const std::string& text) {
    ProfileScope profile(options, "Load module");
    if (loading.contains(file))
        throw Failure("Cyclic import", {file, 0, 0});
    if (modules.contains(file))
        return modules.at(file);
    if (incremental) sources[file] = text;
    loading.insert(file);
    result.dependencies.push_back(file);
    auto module = Parser(*this, file, text).parse();
    loading.erase(file);
    modules[file] = module;
    return module;
}
Parser::Parser(Context& context, const std::string& file, const std::string& text)
    : c(context), tokens([&] { ProfileScope profile(c.options, "Lex source"); return lex(file, text); }()), sourceText(text) {}
void Parser::requireVersion(int minimum, const std::string& feature, const SourceSpan& source) const {
    if (module.languageVersion < minimum)
        throw Failure(feature + " requires !language " + std::to_string(minimum) +
                          "; or newer (this file declares !language " +
                          std::to_string(module.languageVersion) + ";)",
                      source);
}
bool Parser::simpleInteger(size_t begin, size_t end) const {
    if (begin < end && tokens[begin].text == "-")
        ++begin;
    if (end != begin + 1)
        return false;
    const auto& text = tokens[begin].text;
    return !text.empty() && (std::isdigit(static_cast<unsigned char>(text.front())) ||
                             std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_');
}
void Parser::languageHeader() {
    if (!accept("!language"))
        fail("Missing language version: start this file with !language N; or !language latest; (supported "
             "versions: 1.." +
             std::to_string(LanguageVersion) + ")");
    const auto version = take();
    // An explicit number or latest keeps the contract independent of declarations/imports.
    int number = LanguageVersion;
    if (version.text != "latest") {
        if (version.text.empty() || version.text.find_first_not_of("0123456789") != std::string::npos)
            throw Failure("!language requires an integer version literal in 1.." +
                              std::to_string(LanguageVersion) + " or 'latest'",
                          version.span);
        number = 0;
        for (char digit : version.text) {
            number = number * 10 + digit - '0';
            if (number > LanguageVersion)
                break;
        }
    }
    if (number < 1 || number > LanguageVersion)
        throw Failure("Unsupported language version '" + version.text + "'; supported versions: 1.." +
                          std::to_string(LanguageVersion),
                      version.span);
    expect(";");
    module.languageVersion = number;
    if (c.result.dependencies.size() == 1)
        c.result.languageVersion = number;

    // Inspect authored tokens too: unused templates must not hide newer syntax,
    // and each range hint appears once even when a template expands many times.
    std::vector<char> containers;
    for (size_t i = position; i + 1 < tokens.size(); ++i) {
        const auto& token = tokens[i];
        if (token.text == "{" || token.text == "[")
            containers.push_back(token.text.front());
        if ((token.text == "}" || token.text == "]") && !containers.empty())
            containers.pop_back();
        if (token.text == "!language")
            throw Failure("!language must appear exactly once, at the start of the file", token.span);
        if (token.text == "!const" && !containers.empty())
            requireVersion(11, "Loop constants", token.span);
        if (token.text == "!for" && !containers.empty() && containers.back() == '{')
            requireVersion(11, "Object iteration", token.span);
        if (mathToken(token.text) || token.text == "%")
            requireVersion(11, token.text, token.span);
        if (token.text == "!compiler" || token.text == "!alias")
            requireVersion(2, token.text, token.span);
        if (token.text == "!requires" || token.text == "!compiler_assert" || token.text == "!ancestor_uses" ||
            token.text == "!transport" || token.text == "!validate" || token.text == "ConstantString" ||
            token.text == "ResizableString" || (token.text == "Instance" && tokens[i + 1].text == "<"))
            requireVersion(9, token.text == "Instance" ? "Instance template parameters" : token.text,
                           token.span);
        if (packetInfoToken(token.text) || token.text == "!inherit" || token.text == "!reflect" ||
            token.text == "!cast" || token.text == "!name" || token.text == "!select_group" ||
            token.text == "!select_as" || token.text == "!templated_as" || token.text == "!select_from" ||
            token.text == "!insert_control")
            requireVersion(10, token.text, token.span);
        if (token.text == "#definition" || token.text == "!using" || token.text == "using" ||
            token.text == "!transform")
            requireVersion(6, token.text, token.span);
        if (token.text == "!enum" || (token.text == "enum" && i && tokens[i - 1].text == "!export"))
            requireVersion(6, "Enums", token.span);
        if (token.text == "!expandrange") {
            requireVersion(3, "!expandrange", token.span);
            c.result.hints.push_back(
                {"Runtime selection expands into generated selector expressions and bindings for the "
                 "declared records in the range. Large ranges increase output size and runtime binding work; "
                 "prefer a compile-time index or keep the range small. Constant indices are folded.",
                 token.span});
        }
        if ((token.text == "this" || token.text == "ancestor" || token.text == "sibling") &&
            (tokens[i + 1].text == "." || tokens[i + 1].text == "("))
            requireVersion(token.text == "this" ? 2 : 4, token.text + " references", token.span);
        if (token.text == "!ref" && tokens[i + 1].text == "(" && i + 3 < tokens.size()) {
            size_t next = i + 3;
            if (tokens[next].text == "[") {
                size_t end = next + 1;
                int depth = 1;
                for (; end < tokens.size(); ++end) {
                    if (tokens[end].text == "[")
                        ++depth;
                    if (tokens[end].text == "]" && --depth == 0)
                        break;
                }
                if (!simpleInteger(next + 1, end))
                    requireVersion(3, "Array index expressions", tokens[next].span);
                next = end + 1;
            } else if (tokens[next].text == "<") {
                while (next < tokens.size() && tokens[next].text != ">")
                    ++next;
                ++next;
            }
            const auto& instance = tokens[i + 2].text;
            if (instance != "this" && instance != "ancestor" && instance != "sibling" &&
                next + 3 < tokens.size() && tokens[next].text == "." && tokens[next + 2].text == "." &&
                !(tokens[next + 3].text == "present" && next + 4 < tokens.size() &&
                  tokens[next + 4].text == ")"))
                requireVersion(5, "Nested field references", tokens[next + 3].span);
        }
    }
}
void Parser::expandDefinitions() {
    struct Definition {
        std::vector<Token> tokens;
        SourceSpan source;
    };
    std::map<std::string, Definition> definitions;
    std::vector<Token> expanded(tokens.begin(), tokens.begin() + static_cast<ptrdiff_t>(position));
    std::function<void(const Token&, std::set<std::string>&)> expand = [&](const Token& token,
                                                                           std::set<std::string>& active) {
        const auto found = definitions.find(token.text);
        if (found == definitions.end()) {
            expanded.push_back(token);
            return;
        }
        if (active.contains(token.text) || active.size() >= 128)
            throw Failure("Recursive macro expansion: " + token.text, token.span);
        active.insert(token.text);
        c.result.references.push_back({token.span, found->second.source});
        for (const auto& replacement : found->second.tokens) {
            if (expanded.size() >= 100000)
                throw Failure("Macro expansion exceeds 100000 tokens", token.span);
            expand({replacement.text, token.span}, active);
        }
        active.erase(token.text);
    };
    for (size_t i = position; i + 1 < tokens.size(); ++i) {
        if (tokens[i].text == "#definition") {
            requireVersion(6, "#definition", tokens[i].span);
            const auto lineEnd = sourceText.find_first_of("\r\n", tokens[i].span.end);
            if (++i >= tokens.size() - 1 || tokens[i].span.begin >= lineEnd ||
                !validIdentifier(tokens[i].text))
                throw Failure("#definition requires a name on the same line", tokens[i - 1].span);
            const auto name = tokens[i];
            if (definitions.contains(name.text))
                throw Failure("Duplicate macro '" + name.text + "'", name.span);
            Definition definition{{}, name.span};
            while (i + 1 < tokens.size() - 1 && tokens[i + 1].span.begin < lineEnd)
                definition.tokens.push_back(tokens[++i]);
            definitions.emplace(name.text, definition);
            c.result.symbols.push_back(
                {name.text, "macro", "Token macro; expanded after its definition", name.span});
        } else {
            std::set<std::string> active;
            expand(tokens[i], active);
        }
    }
    expanded.push_back(tokens.back());
    tokens = std::move(expanded);
}
// Keep the declaration shape for reflection. Packet and slot layout still use flattened leaves.
Json Parser::reflect(const std::string& name, const SourceSpan& span) {
    if (!module.structures.contains(name))
        throw Failure("Unknown structure '" + name + "' in !reflect", span);
    const auto& structure = module.structures.at(name);
    c.result.references.push_back({span, structure.source});
    const auto descriptor = [](const Structure& type) {
        Json own = Json::array();
        for (const auto& member : type.members)
            if (member.at("owner") == type.name)
                own.push_back(member);
        return Json{{"name", type.name},
                    {"own_fields", std::move(own)},
                    {"fields", type.members},
                    {"bases", type.bases},
                    {"base", type.bases.empty() ? "" : type.bases.front()}};
    };
    auto result = descriptor(structure);
    auto& derived = result["derived"] = Json::array();
    for (const auto& child : structureOrder) {
        const auto& type = module.structures.at(child);
        if (std::find(type.bases.begin(), type.bases.end(), name) != type.bases.end()) {
            auto item = descriptor(type);
            item["index"] = derived.size();
            derived.push_back(std::move(item));
        }
    }
    return result;
}
const Json* Parser::staticVariable(const std::string& name) const {
    if (const auto it = templateArguments.find(name); it != templateArguments.end() && it->second.kind == "Pack")
        return &it->second.value;
    if (const auto it = iterations.find(name); it != iterations.end())
        return &it->second;
    if (const auto it = module.constants.find(name);
        it != module.constants.end() && !it->second.value.is_number_integer())
        return &it->second.value;
    return nullptr;
}
bool Parser::staticLength() const {
    return (peek().text == "!length" || peek().text == "!max_length") && position + 2 < tokens.size() &&
           tokens[position + 2].text != "!ref";
}
int64_t Parser::length() {
    const auto start = take();
    expect("(");
    if (module.structures.contains(peek().text)) {
        auto type = take();
        expect(".");
        std::string path = identifier().text;
        while (accept("."))
            path += "." + identifier().text;
        expect(")");
        const auto& structure = module.structures.at(type.text);
        if (start.text == "!max_length") {
            for (const auto& field : structure.fields)
                if (field.name == path && (arrayField(field) || textField(field)) && field.max >= 0) {
                    c.result.references.push_back({type.span, structure.source});
                    return field.max;
                }
        }
        const auto& arrays = structure.arrays;
        if (!arrays.contains(path))
            throw Failure(start.text == "!length" ? "!length requires a fixed array member"
                                                  : "!max_length requires a bounded array or string member", type.span);
        return arrays.at(path);
    }
    if (validIdentifier(peek().text) && !staticVariable(peek().text) &&
        !templateArguments.contains(peek().text))
        throw Failure("!length takes a packet field via !ref, a static array or a string", peek().span);
    const auto data = staticValue();
    expect(")");
    if (data.is_array())
        return static_cast<int64_t>(data.size());
    if (!data.is_string())
        throw Failure("!length takes a static array, string or packet field", start.span);
    return characters(data);
}
Json Parser::mathCall(size_t depth) {
    const auto site = position;
    const auto function = take();
    requireVersion(11, function.text, function.span);
    expect("(");
    const auto first = staticExpression(depth + 1);
    if (function.text == "!find") {
        expect(",");
        const auto wanted = staticExpression(depth + 1);
        expect(")");
        if (!first.is_array())
            throw Failure("!find expects a static array", function.span);
        const auto found = std::find(first.begin(), first.end(), wanted);
        return found == first.end() ? int64_t(-1) : int64_t(found - first.begin());
    }
    if (function.text == "!min" || function.text == "!max") {
        auto best = first;
        staticNumber(best, function.span);
        expect(",");
        do {
            auto next = staticExpression(depth + 1);
            staticNumber(next, function.span);
            if (function.text == "!min" ? next < best : best < next)
                best = std::move(next);
        } while (accept(","));
        expect(")");
        return best;
    }
    if (function.text == "!rand") {
        expect(",");
        const auto last = staticExpression(depth + 1);
        std::optional<int64_t> digits;
        if (accept(","))
            digits = staticInteger(staticExpression(depth + 1), function.span);
        expect(")");
        uint64_t seed = 0;
        if (const auto it = module.constants.find("SEED"); it != module.constants.end()) {
            seed = staticInteger(it->second.value, it->second.source);
            c.result.references.push_back({function.span, it->second.source});
        }
        if (!randomSites.contains(site))
            throw Failure("!rand in a template argument requires an earlier constant", function.span);
        const auto siteKey = mixSample(seed + mixSample(randomSites.at(site)));
        return randomValue(first, last, digits, siteKey ^ iterationKey, function.span);
    }
    const auto number = staticNumber(first, function.span);
    if (function.text == "!round") {
        const auto digits = accept(",") ? staticInteger(staticExpression(depth + 1), function.span) : 0;
        expect(")");
        return rounded(number, digits, function.span);
    }
    expect(")");
    return function.text == "!sin" ? std::sin(number) : std::cos(number);
}

// Evaluate only static operands. Native !expr trees retain their runtime types and operators.
Json Parser::staticExpression(size_t depth, std::string* enumType, int minimum) {
    if (depth > 128)
        fail("Static expression nesting limit exceeded");
    Json result;
    if (peek().text == "(" || peek().text == "!expr") {
        accept("!expr");
        expect("(");
        result = staticExpression(depth + 1, enumType);
        expect(")");
    } else if (peek().text == "-" && tokens.at(position + 1).text.find_first_of("0123456789") != 0) {
        const auto op = take();
        result = staticArithmetic(0, op, staticExpression(depth + 1, nullptr, 3));
    } else {
        result = staticValue(depth, enumType);
    }
    while (true) {
        const auto& op = peek();
        const int precedence = op.text == "+" || op.text == "-"                     ? 1
                               : op.text == "*" || op.text == "/" || op.text == "%" ? 2
                                                                                    : 0;
        if (!precedence || precedence < minimum)
            return result;
        take();
        auto rhs = staticExpression(depth + 1, nullptr, precedence + 1);
        result = staticArithmetic(result, op, rhs);
    }
}
Json Parser::staticValue(size_t depth, std::string* enumType) {
    if (depth > 128)
        fail("Static value nesting limit exceeded");
    const auto start = peek();
    Json result;
    const Json* view = &result; // Members are followed in place: an imported table can be large.
    if (mathToken(start.text))
        result = mathCall(depth);
    else if (module.languageVersion >= 11 &&
             (start.text == "-" || start.text.find_first_of("0123456789") == 0)) {
        auto literal = take().text;
        if (literal == "-")
            literal += take().text;
        result = Json::parse(literal, nullptr, false);
        if (!result.is_number())
            throw Failure("Expected a finite number", start.span);
        if (result.is_number_integer())
            result = staticInteger(result, start.span);
        else if (literal.find_first_of(".eE") == std::string::npos)
            throw Failure("Integer literal exceeds signed 64-bit range", start.span);
    } else if (peek().text == "!reflect" && tokens.at(position + 1).text == "<") {
        take();
        expect("<");
        const auto type = typeIdentifier();
        expect(">");
        expect(":");
        expect(":");
        expect("elements_ordered");
        const auto found = module.enumerations.find(type.text);
        if (found == module.enumerations.end())
            throw Failure("elements_ordered expects an enum type", type.span);
        c.result.references.push_back({type.span, found->second.source});
        if (enumType)
            *enumType = type.text;
        result = Json::array();
        result.get_ref<Json::array_t&>().resize(found->second.members.size());
        for (const auto& [name, member] : found->second.members)
            result.at(member.ordinal) = member.value;
    } else if (accept("!reflect")) {
        expect("(");
        std::string name;
        if (staticVariable(peek().text) || templateArguments.contains(peek().text)) {
            auto argument = staticValue(depth + 1);
            if (!argument.is_string())
                throw Failure("!reflect expects a structure type", start.span);
            name = argument.get<std::string>();
        } else
            name = identifier().text;
        expect(")");
        result = reflect(name, start.span);
    } else if (accept("[")) {
        result = Json::array();
        while (!accept("]")) {
            if (result.size() >= 10000)
                fail("Static array exceeds 10000 elements");
            result.push_back(module.languageVersion >= 11 ? staticExpression(depth + 1)
                                                          : staticValue(depth + 1));
            if (accept("]"))
                break;
            expect(",");
        }
    } else if (const auto* variable = staticVariable(start.text)) {
        take();
        view = variable;
        if (enumType) {
            if (iterations.contains(start.text) && iterationEnums.contains(start.text))
                *enumType = iterationEnums.at(start.text);
            else if (module.constants.contains(start.text))
                *enumType = module.constants.at(start.text).elementEnum;
        }
    } else if (start.text.starts_with('"'))
        result = string();
    else if (templateArguments.contains(start.text))
        result = templateArguments.at(take().text).value;
    else if (start.text == "true" || start.text == "false")
        result = take().text == "true";
    else if (staticLength())
        result = length();
    else
        result = integer();
    return staticPath(*view, start.span, depth);
}
// Follows `.member`, `[index]` and `[*]` from a static value, up to an optional `?? default`.
// Without a default a missing entry fails, or yields null when `absent` can report it.
Json Parser::staticPath(const Json& base, const SourceSpan& source, size_t depth, bool* projected,
                        bool* absent) {
    if (depth > 128)
        fail("Static value nesting limit exceeded");
    Json result;
    const Json* view = &base;
    std::optional<Failure> missing;
    while ((peek().text == "." || peek().text == "[") && position != lookupAt) {
        if (peek().text == "[" && tokens.at(position + 1).text == "*" && tokens.at(position + 2).text == "]") {
            const auto star = tokens.at(position + 1).span;
            requireVersion(11, "[*]", star);
            position += 3;
            if (missing)
                continue;
            if (!view->is_array())
                throw Failure("[*] expects a static array", star);
            // The rest of the path, default included, applies to every element.
            const auto rest = position;
            Json list = Json::array();
            for (const auto& element : *view) {
                position = rest;
                bool nested = false;
                auto item = staticPath(element, source, depth + 1, &nested, absent);
                if (absent && *absent)
                    return nullptr;
                if (nested)
                    for (auto& entry : item)
                        list.push_back(std::move(entry));
                else
                    list.push_back(std::move(item));
            }
            if (list.size() > 100000)
                throw Failure("[*] exceeds 100000 elements", star);
            if (view->empty()) {
                bool skipped = false;
                staticPath(nullptr, source, depth + 1, nullptr, &skipped);
            }
            if (projected)
                *projected = true;
            return list;
        }
        if (accept(".")) {
            const auto key = identifier();
            const bool first = key.text == "first_index" && view->is_array();
            if (!first && !missing) {
                if (view->is_object() && view->contains(key.text))
                    view = &view->at(key.text);
                else
                    missing.emplace("Unknown static member '" + key.text + "'", key.span);
            }
            if (!missing &&
                (first || ((key.text == "fields" || key.text == "own_fields") && peek().text == "("))) {
                expect("(");
                const auto base = memberName();
                auto name = base.text;
                if (templateArguments.contains(name) && templateArguments.at(name).kind == "Type")
                    name = templateArguments.at(name).value.get<std::string>();
                if (!module.structures.contains(name))
                    throw Failure("Unknown reflected field base '" + name + "'", base.span);
                c.result.references.push_back({base.span, module.structures.at(name).source});
                expect(")");
                Json matches = Json::array();
                size_t matchIndex = 0;
                for (; matchIndex < view->size(); ++matchIndex) {
                    const auto& field = view->at(matchIndex);
                    if (!field.is_object() || !field.contains("type") || !field.at("type").is_string())
                        throw Failure("Expected reflected fields", key.span);
                    const auto type = module.structures.find(field.at("type").get<std::string>());
                    if (type == module.structures.end())
                        continue;
                    const auto& bases = type->second.bases;
                    if (type->first == name || std::find(bases.begin(), bases.end(), name) != bases.end()) {
                        if (first)
                            break;
                        auto match = field;
                        match["position"] = matches.size();
                        matches.push_back(std::move(match));
                    }
                }
                result = first ? Json(matchIndex == view->size() ? int64_t(-1) : int64_t(matchIndex))
                               : std::move(matches);
                view = &result;
            }
        } else {
            expect("[");
            const auto index = module.languageVersion >= 11
                                   ? staticInteger(staticExpression(depth + 1), source)
                                   : integer();
            expect("]");
            if (missing)
                continue;
            if (view->is_array() && index >= 0 && static_cast<size_t>(index) < view->size())
                view = &view->at(static_cast<size_t>(index));
            else
                missing.emplace("Static array index out of bounds", source);
        }
    }
    if (peek().text == "??") {
        requireVersion(11, "Static defaults", take().span);
        auto fallback = peek().text == "(" ? staticExpression(depth + 1) : staticValue(depth + 1);
        if (missing)
            return fallback;
    } else if (missing) {
        if (!absent)
            throw *missing;
        *absent = true;
        return nullptr;
    }
    return *view;
}
// The `[` of the first index on a static path that is only known at runtime.
std::optional<size_t> Parser::runtimeIndex(size_t at) const {
    while (tokens[at].text == "." || tokens[at].text == "[") {
        if (tokens[at].text == ".") {
            at += 2;
            if (at >= tokens.size())
                return std::nullopt;
            continue;
        }
        const auto bracket = at;
        size_t nesting = 0;
        do {
            const auto& text = tokens[at].text;
            if (text.empty())
                return std::nullopt;
            if (text == "!ref" || ((text == "this" || text == "ancestor" || text == "sibling") &&
                                   (tokens[at + 1].text == "." || tokens[at + 1].text == "(")))
                return bracket;
            nesting += text == "[" || text == "(";
            nesting -= text == "]" || text == ")";
            ++at;
        } while (nesting);
    }
    return std::nullopt;
}
bool Parser::runtimeLookup() const {
    const auto at = peek().text == "!length" ? position + 2 : position;
    return module.languageVersion >= 11 && at < tokens.size() && staticVariable(tokens[at].text) &&
           runtimeIndex(at + 1);
}
// Entries become rows of equal width in one string, so a runtime index costs one slice however
// long the table is. A blank row on either side makes -1 and the length mean "no entry".
Json Parser::lookup() {
    const bool length = accept("!length");
    if (length)
        expect("(");
    const auto begin = peek().span;
    if (transformActive)
        throw Failure("Field transforms cannot look up a constant at runtime", begin);
    const auto outer = std::exchange(lookupAt, *runtimeIndex(position + 1));
    const auto table = staticValue();
    lookupAt = outer;
    if (!table.is_array() || table.empty())
        throw Failure("A runtime index needs a static array with entries", begin);
    expect("[");
    if (++indexDepth > 128)
        fail("Maximum reference index depth exceeded");
    const auto indexSource = peek().span;
    auto index = IntegerExpression(expression(), indexSource).lower(true, true);
    --indexDepth;
    expect("]");
    if (runtimeIndex(position))
        fail("A lookup takes one runtime index");
    const auto rest = position;
    std::vector<Json> values;
    for (const auto& entry : table) {
        position = rest;
        bool absent = false;
        auto item = staticPath(entry, begin, 0, nullptr, &absent);
        if (length && !absent) {
            if (!item.is_array() && !item.is_string())
                throw Failure("!length takes a static array, string or packet field", begin);
            item = static_cast<int64_t>(item.is_array() ? item.size() : characters(item));
        } else if (length)
            item = 0;
        values.push_back(absent && !length ? Json() : std::move(item));
    }
    auto span = begin;
    span.end = tokens.at(position - 1).span.end;
    if (length)
        expect(")");
    const auto typed = std::find_if(values.begin(), values.end(), [](const Json& v) { return !v.is_null(); });
    if (typed == values.end())
        throw Failure("No entry of the static array has this member", span);
    const std::string kind = typed->is_string()           ? "string"
                             : typed->is_boolean()        ? "boolean"
                             : typed->is_number_integer() ? "integer"
                                                          : "";
    for (const auto& item : values)
        if (kind.empty() || !(item.is_null() || (kind == "string"    ? item.is_string()
                                                 : kind == "boolean" ? item.is_boolean()
                                                                     : item.is_number_integer())))
            throw Failure("A runtime lookup needs entries that are all strings, all integers or all booleans",
                          span);
    int64_t minimum = 0;
    if (kind == "integer")
        for (const auto& item : values)
            if (!item.is_null())
                minimum = std::min(minimum, staticInteger(item, span));
    std::vector<std::string> rows;
    for (const auto& item : values) {
        if (kind == "string") {
            rows.push_back(item.is_null() ? "" : item.get<std::string>());
            if (!keptAsText(rows.back()))
                throw Failure("The game would not keep '" + rows.back() +
                                  "' as text in a runtime lookup; use a number, or start a label with \\u00a7r",
                              span);
        } else if (kind == "boolean")
            rows.push_back(item == true ? "1" : "0");
        else {
            const auto number = item.is_null() ? 0 : staticInteger(item, span);
            if (number > 2147483647LL || minimum < -2147483647LL || number - minimum > 2147483647LL)
                throw Failure("A runtime lookup needs integers that fit in signed 32 bits", span);
            rows.push_back(std::to_string(number - minimum));
        }
    }
    size_t width = 1;
    for (const auto& row : rows)
        width = std::max(width, row.size());
    // String subtraction deletes every occurrence, so the lead and the padding appear in no entry.
    std::string marks;
    for (const char mark : std::string("~^|`;:&@!?_"))
        if (marks.size() < 2 && std::none_of(rows.begin(), rows.end(), [&](const std::string& row) {
                return row.find(mark) != std::string::npos;
            }))
            marks += mark;
    if (marks.size() < 2)
        throw Failure("The entries use every separator a runtime lookup could reserve", span);
    const bool text = kind == "string";
    const std::string blank = text ? std::string(width, marks[1]) : [&] {
        auto zero = std::to_string(-minimum);
        width = std::max(width, zero.size());
        return std::string(width - zero.size(), '0') + zero;
    }();
    std::string data = marks.substr(0, 1) + blank;
    for (const auto& row : rows) {
        const auto fill = width - row.size();
        data += text ? row + std::string(fill, marks[1]) : std::string(fill, '0') + row;
    }
    data += blank;
    return {{"__jx", "ref"},
            {"lookup", {{"kind", kind}, {"data", data}, {"width", width}, {"minimum", minimum},
                        {"pad", text ? marks.substr(1) : ""}}},
            {"index", std::move(index)},
            {"source", spanJson(span)}};
}
Token Parser::memberName() {
    if (peek().text != "!name")
        return identifier();
    auto name = take();
    expect("(");
    const auto result = staticValue();
    name.span.end = expect(")").span.end;
    if (!result.is_string() || !validIdentifier(result.get<std::string>()))
        throw Failure("!name needs a static identifier", name.span);
    name.text = result.get<std::string>();
    return name;
}
bool Parser::declared(const std::string& name) const {
    return constants.contains(name) || module.constants.contains(name) || module.structures.contains(name) ||
           module.enumerations.contains(name) || module.builtinAliases.contains(name);
}

Parser::Range Parser::parseRange() {
    expect("range");
    expect("(");
    const auto bound = [&]() {
        const auto source = peek().span;
        return module.languageVersion >= 11 ? staticInteger(staticExpression(), source) : integer();
    };
    int64_t start = 0, end = bound(), step = 1;
    if (accept(",")) {
        start = end;
        end = bound();
        if (accept(","))
            step = bound();
    }
    expect(")");
    if (step <= 0 || start < 0 || end < start || end > 1000000 ||
        (end > start && (end - start - 1) / step >= 10000))
        fail("range requires 0 <= start <= end <= 1000000, positive step and at most 10000 iterations");
    return {start, step, start == end ? 0 : 1 + (end - start - 1) / step};
}

void Parser::forLoop(Json& output, const std::string& path, size_t depth) {
    const auto variable = identifier();
    expect("in");
    if (depth > 128)
        fail("Maximum nesting depth exceeded");
    const bool members = output.is_object();
    if (members)
        requireVersion(11, "Object iteration", variable.span);
    const bool range = peek().text == "range";
    std::string enumType;
    Json values;
    auto [start, step, count] = range ? parseRange() : Range{0, 1, 0};
    if (!range) {
        requireVersion(10, "Static iteration", variable.span);
        values = staticValue(0, &enumType);
        if (!values.is_array())
            throw Failure("!for expects a static array or range", variable.span);
        if (values.size() > 10000)
            throw Failure("Static iteration exceeds 10000 elements", variable.span);
        count = static_cast<int64_t>(values.size());
    }
    if ((!range || module.languageVersion >= 11) &&
        (staticVariable(variable.text) || templateArguments.contains(variable.text) ||
         constants.contains(variable.text) ||
         (module.languageVersion >= 11 && (builtinType(variable.text) || declared(variable.text)))))
        throw Failure("Static iteration variable already declared", variable.span);
    if (members && peek().text != "{")
        fail("Object iteration requires a member block");
    if (!count && (!range || module.languageVersion >= 11)) {
        // An empty iterable has no element with which to specialize the body.
        size_t nesting = 0;
        while (nesting ||
               (peek().text != "," && peek().text != "]" && peek().text != "}" && peek().text != ";")) {
            if (peek().text.empty())
                fail("Unterminated static loop body");
            const auto token = take();
            if (token.text == "{" || token.text == "(" || token.text == "[")
                ++nesting;
            if (token.text == "}" || token.text == ")" || token.text == "]") {
                if (!nesting)
                    throw Failure("Invalid static loop body", token.span);
                --nesting;
            }
        }
        return;
    }
    const auto body = position;
    const bool insert =
        !range && !members && peek().text == "{" && tokens.at(position + 1).text == "!insert_control";
    auto previous = constants.extract(variable.text);
    if (!range)
        iterationEnums[variable.text] = enumType;
    const auto parentKey = iterationKey;
    ++loopDepth;
    for (int64_t n = 0; n < std::max<int64_t>(1, count); ++n) {
        const auto index = start + n * step;
        iterationKey = mixSample(parentKey + index);
        if (range)
            constants[variable.text] = index;
        else
            iterations[variable.text] = values.at(n);
        position = body;
        if (members) {
            if (++expandedValues > 100000)
                fail("Expansion exceeds 100000 values");
            expect("{");
            objectMembers(output, path, depth + 1);
        } else {
            if (insert)
                expect("{");
            auto item = value(path + "/" + std::to_string(output.size()), depth + 1);
            if (count)
                output.push_back(std::move(item));
            if (insert) {
                accept(";");
                expect("}");
            }
        }
    }
    --loopDepth;
    iterationKey = parentKey;
    if (range) {
        constants.erase(variable.text);
        constants.insert(std::move(previous));
    } else {
        iterationEnums.erase(variable.text);
        iterations.erase(variable.text);
    }
}
Token Parser::typeIdentifier() {
    auto type = memberName();
    if (module.builtinAliases.contains(type.text)) {
        const auto& alias = module.builtinAliases.at(type.text);
        c.result.references.push_back({type.span, alias.source});
        type.text = alias.target;
    }
    return type;
}
void Parser::usingAlias(bool exported) {
    const auto name = identifier();
    requireVersion(6, "!using", name.span);
    static const std::set<std::string> aliasTargets{"Radix", "Boolean", "Array", "ItemSlot",
                                                    "Integer", "Control", "Type", "String"};
    if (builtinType(name.text) || declared(name.text))
        throw Failure("Duplicate or reserved alias '" + name.text + "'", name.span);
    expect("=");
    const auto target = typeIdentifier();
    if (target.text == "String" || target.text == "Control" || target.text == "Type")
        requireVersion(8, "Template type aliases", target.span);
    expect(";");
    if (aliasTargets.contains(target.text)) {
        module.builtinAliases[name.text] = {target.text, name.span, exported};
        c.result.symbols.push_back({name.text, "type alias", target.text, name.span});
    } else if (module.structures.contains(target.text)) {
        auto structure = module.structures.at(target.text);
        c.result.references.push_back({target.span, structure.source});
        structure.name = name.text;
        structure.source = name.span;
        structure.exported = exported;
        module.structures[name.text] = structure;
        c.result.symbols.push_back({name.text, "structure", "Alias of " + target.text, name.span});
        for (const auto& field : structure.fields)
            c.result.symbols.push_back({name.text + "." + field.name, "field", field.kind, field.source});
    } else if (module.enumerations.contains(target.text)) {
        auto enumeration = module.enumerations.at(target.text);
        c.result.references.push_back({target.span, enumeration.source});
        enumeration.name = name.text;
        enumeration.source = name.span;
        enumeration.exported = exported;
        module.enumerations[name.text] = enumeration;
        c.result.symbols.push_back({name.text, "enum", "Alias of " + target.text, name.span});
        for (const auto& [member, data] : enumeration.members) {
            constants[name.text + "." + member] = data.value;
            c.result.symbols.push_back(
                {name.text + "." + member, "enum member", std::to_string(data.value), data.source});
        }
    } else if (module.languageVersion >= 11 && module.constants.contains(target.text)) {
        const auto& original = module.constants.at(target.text);
        module.constants[name.text] = {original.value, name.span, exported, original.elementEnum};
        if (original.value.is_number_integer())
            constants[name.text] = staticInteger(original.value, name.span);
        c.result.references.push_back({target.span, original.source});
        const auto detail = original.value.is_number() ? original.value.dump()
                                                       : "Static " + std::string(original.value.type_name());
        c.result.symbols.push_back({name.text, "constant", detail, name.span});
    } else if (constants.contains(target.text)) {
        const auto value = constants.at(target.text);
        constants[name.text] = value;
        module.constants[name.text] = {value, name.span, exported};
        if (module.constants.contains(target.text))
            c.result.references.push_back({target.span, module.constants.at(target.text).source});
        c.result.symbols.push_back({name.text, "constant", std::to_string(value), name.span});
    } else
        throw Failure("Unknown alias target '" + target.text + "'", target.span);
}
Token Parser::identifier() {
    if (!validIdentifier(peek().text))
        fail("Expected identifier");
    return take();
}
Token Parser::instanceName(bool indexed) {
    auto token = peek();
    if (token.text.starts_with('"'))
        token.text = string();
    else {
        token = identifier();
        if (accept("<")) {
            token.text += std::to_string(integer());
            token.span.end = expect(">").span.end;
        } else if (indexed && accept("[")) {
            arrayReferences.emplace_back(token.text, token.span);
            token.text += "_" + std::to_string(integer());
            token.span.end = expect("]").span.end;
        }
    }
    if (token.text == "this" || token.text == "ancestor" || token.text == "sibling")
        throw Failure("Native reference contexts are reserved instance names", token.span);
    if (!validIdentifier(token.text))
        throw Failure("Instance name must be an identifier after interpolation", token.span);
    return token;
}
std::string Parser::string() {
    if (peek().text.empty() || peek().text.front() != '"')
        fail("Expected string");
    auto token = take();
    for (const auto& [name, source] : parameterSources) {
        for (const auto& marker : {"${" + name + "}", "<" + name + ">"}) {
            size_t cursor = 0;
            while ((cursor = token.text.find(marker, cursor)) != std::string::npos) {
                const auto begin = token.span.begin + cursor + (marker.starts_with("${") ? 2 : 1);
                c.result.references.push_back({{token.span.file, begin, begin + name.size()}, source});
                cursor += marker.size();
            }
        }
    }
    try {
        auto value = std::all_of(token.text.begin(), token.text.end(),
                                 [](unsigned char ch) { return ch >= 0x20 && ch < 0x80 && ch != '\\'; })
                         ? token.text.substr(1, token.text.size() - 2)
                         : Json::parse(token.text).get<std::string>();
        if (value.find("${") == std::string::npos && value.find('<') == std::string::npos)
            return value;
        // Replace authored interpolation markers once; inserted string data is not re-interpolated.
        std::string interpolated;
        size_t cursor = 0;
        static const std::regex marker(R"(\$\{([A-Za-z_][A-Za-z_0-9.]*)\})");
        for (std::sregex_iterator it(value.begin(), value.end(), marker), end; it != end; ++it) {
            const auto name = (*it)[1].str();
            std::string replacement;
            if (templateArguments.contains(name) && templateArguments.at(name).kind != "Type") {
                const auto& argument = templateArguments.at(name).value;
                replacement = argument.is_string() ? argument.get<std::string>() : argument.dump();
            } else if (constants.contains(name)) replacement = std::to_string(constants.at(name));
            else if (const auto* data = staticVariable(name.substr(0, name.find('.')))) {
                size_t dot = name.find('.');
                while (dot != std::string::npos) {
                    const auto next = name.find('.', dot + 1);
                    const auto key = name.substr(dot + 1, next - dot - 1);
                    if (!data->is_object() || !data->contains(key))
                        throw Failure("Unknown interpolation member '" + key + "'", token.span);
                    data = &data->at(key);
                    dot = next;
                }
                if (!data->is_primitive())
                    throw Failure("Interpolation needs a scalar", token.span);
                replacement = data->is_string() ? data->get<std::string>() : data->dump();
            } else continue;
            const auto offset = static_cast<size_t>(it->position());
            interpolated += value.substr(cursor, offset - cursor) + replacement;
            cursor = offset + static_cast<size_t>(it->length());
        }
        interpolated += value.substr(cursor);
        value = std::move(interpolated);
        if (value.find('<') == std::string::npos)
            return value;
        const auto atSign = value.find('@');
        const auto limit = atSign == std::string::npos ? value.size() : atSign;
        static const std::regex angle("<([A-Za-z_][A-Za-z_0-9]*)>");
        std::string prefix = value.substr(0, limit), expanded;
        cursor = 0;
        for (std::sregex_iterator it(prefix.begin(), prefix.end(), angle), end; it != end; ++it) {
            const auto name = (*it)[1].str();
            if (!constants.contains(name))
                continue;
            const auto at = static_cast<size_t>(it->position());
            expanded += prefix.substr(cursor, at - cursor) + std::to_string(constants.at(name));
            cursor = at + static_cast<size_t>(it->length());
        }
        expanded += prefix.substr(cursor);
        return expanded + value.substr(limit);
    } catch (const Failure&) {
        throw;
    } catch (const std::exception&) {
        throw Failure("Invalid JSON string", token.span);
    }
}
Token Parser::constantToken() {
    auto token = take();
    if (templateArguments.contains(token.text) || !module.enumerations.contains(token.text))
        return token;
    requireVersion(6, "Enum values", token.span);
    const auto& enumeration = module.enumerations.at(token.text);
    const auto typeSource = token.span;
    if (accept(":")) {
        requireVersion(10, "Scoped enum members", token.span);
        expect(":");
    } else
        expect(".");
    const auto member = memberName();
    if (!enumeration.members.contains(member.text))
        throw Failure("Unknown enum member '" + token.text + "." + member.text + "'", member.span);
    c.result.references.push_back({typeSource, enumeration.source});
    c.result.references.push_back({member.span, enumeration.members.at(member.text).source});
    token.text += "." + member.text;
    token.span.end = member.span.end;
    return token;
}
int64_t Parser::integer() {
    if (staticLength())
        return length();
    if (mathToken(peek().text)) {
        const auto source = peek().span;
        return staticInteger(mathCall(0), source);
    }
    if (staticVariable(peek().text)) {
        const auto number = staticValue();
        if (!number.is_number_integer())
            fail("Expected static integer");
        return number.get<int64_t>();
    }
    const bool negative = accept("-");
    auto token = constantToken();
    if (constants.contains(token.text)) {
        if (parameterSources.contains(token.text))
            c.result.references.push_back({token.span, parameterSources.at(token.text)});
        else if (module.constants.contains(token.text))
            c.result.references.push_back({token.span, module.constants.at(token.text).source});
        const auto number = constants.at(token.text);
        if (negative && number == INT64_MIN)
            throw Failure("Integer argument overflow", token.span);
        return negative ? -number : number;
    }
    if (negative)
        token.text = "-" + token.text;
    try {
        size_t used = 0;
        auto result = std::stoll(token.text, &used);
        if (used != token.text.size())
            throw std::invalid_argument("integer");
        return result;
    } catch (const std::exception&) {
        throw Failure("Expected signed integer", token.span);
    }
}
void Parser::constant(bool exported) {
    std::string elementEnum;
    if (peek().text == "Array" && tokens.at(position + 1).text == "<") {
        const auto array = take();
        requireVersion(10, "Static enum arrays", array.span);
        expect("<");
        const auto type = typeIdentifier();
        if (!module.enumerations.contains(type.text))
            throw Failure("Static enum arrays need an enum element type", type.span);
        elementEnum = type.text;
        c.result.references.push_back({type.span, module.enumerations.at(type.text).source});
        expect(">");
    }
    auto name = identifier();
    expect("=");
    if (builtinType(name.text) || declared(name.text))
        throw Failure("Duplicate or reserved declaration '" + name.text + "'", name.span);
    if (module.languageVersion >= 11 || !elementEnum.empty() || peek().text == "[" ||
        peek().text.starts_with('"') || peek().text == "!reflect" || staticVariable(peek().text)) {
        requireVersion(10, "Static constants", name.span);
        std::string enumType;
        auto data = module.languageVersion >= 11 ? staticExpression(0, &enumType) : staticValue(0, &enumType);
        if (!elementEnum.empty() && (enumType != elementEnum || !data.is_array()))
            throw Failure("Expected a reflected array of " + elementEnum, name.span);
        expect(";");
        if (data.is_number_integer())
            constants[name.text] = data.get<int64_t>();
        module.constants[name.text] = {data, name.span, exported, enumType};
        const auto detail = data.is_number() ? data.dump() : "Static " + std::string(data.type_name());
        c.result.symbols.push_back({name.text, "constant", detail, name.span});
        return;
    }
    const auto source = peek().span;
    const auto start = position;
    const bool wrapped = accept("!expr");
    if (wrapped)
        expect("(");
    auto pieces = expression();
    if (wrapped)
        expect(")");
    if (!simpleInteger(start, position))
        requireVersion(2, "Constant arithmetic", source);
    auto evaluated = IntegerExpression(pieces, source).lower(true, true);
    if (!evaluated.is_number_integer())
        throw Failure("Constant declarations require integer arithmetic using earlier constants", source);
    auto number = evaluated.get<int64_t>();
    expect(";");
    constants[name.text] = number;
    module.constants[name.text] = {number, name.span, exported};
    c.result.symbols.push_back({name.text, "constant", std::to_string(number), name.span});
}
// `as data` imports a whole JSON file as one static constant of this module.
void Parser::importData() {
    const auto directive = expect("!import");
    const auto name = identifier();
    requireVersion(11, "JSON data import", directive.span);
    expect("as");
    expect("data");
    expect("from");
    const auto pathToken = peek();
    const auto path = string();
    expect(";");
    if (builtinType(name.text) || declared(name.text))
        throw Failure("Duplicate or reserved declaration '" + name.text + "'", name.span);
    if (!path.ends_with(".json"))
        throw Failure("Data imports read .json files; import declarations with !import { Name } from ...",
                      pathToken.span);
    if (!c.options.resolveImport)
        throw Failure("Imports require a host resolver", pathToken.span);
    Source source;
    try {
        ProfileScope profile(c.options, "Resolve and read import");
        source = c.options.resolveImport(pathToken.span.file, path);
    } catch (const Failure&) {
        throw;
    } catch (const std::exception& e) {
        throw Failure(e.what(), pathToken.span);
    }
    // Hosts invalidate cached output when the data changes, as for a module.
    if (std::find(c.result.dependencies.begin(), c.result.dependencies.end(), source.id) ==
        c.result.dependencies.end())
        c.result.dependencies.push_back(source.id);
    if (c.incremental) {
        c.sources[source.id] = source.text;
        c.importEdges.push_back(
            {{"importer", pathToken.span.file}, {"specifier", path}, {"resolved", source.id}});
    }
    Json data;
    try {
        data = Json::parse(source.text, nullptr, true, true);
    } catch (const nlohmann::json::parse_error& e) {
        const auto at = std::min(e.byte ? e.byte - 1 : 0, source.text.size());
        throw Failure("Invalid JSON", {source.id, at, std::min(at + 1, source.text.size())});
    }
    const auto detail = "Static " + std::string(data.type_name());
    if (data.is_number_integer())
        constants[name.text] = staticInteger(data, pathToken.span);
    module.constants[name.text] = {std::move(data), name.span, false};
    c.result.references.push_back({name.span, {source.id, 0, 0}});
    c.result.symbols.push_back({name.text, "constant", detail, name.span});
}
void Parser::compilerOptions() {
    expect("!compiler");
    const auto enabled = [&]() {
        const auto setting = identifier();
        if (setting.text != "enable" && setting.text != "disable")
            throw Failure("Expected enable or disable", setting.span);
        return setting.text == "enable";
    };
    if (accept("verbose")) {
        module.verbose = enabled();
        accept(";");
        return;
    }
    expect("optimize");
    const auto option = identifier();
    static const std::map<std::string, bool Optimization::*> switches{
        {"fold", &Optimization::fold},          {"constexpr", &Optimization::constexprExpressions},
        {"bindings", &Optimization::bindings},  {"trees", &Optimization::trees},
        {"payloads", &Optimization::payloads},  {"names", &Optimization::names},
        {"decoders", &Optimization::decoders},  {"relays", &Optimization::relays},
        {"placement", &Optimization::placement}};
    if (option.text == "disable" || option.text == "max") {
        for (const auto& [name, member] : switches)
            module.optimization.*member = option.text == "max";
    } else if (const auto it = switches.find(option.text); it != switches.end()) {
        module.optimization.*it->second = enabled();
    } else {
        throw Failure("Unknown compiler optimization option '" + option.text + "'", option.span);
    }
    accept(";");
}

void Parser::enumeration(bool exported) {
    auto name = identifier();
    requireVersion(6, "Enums", name.span);
    if (builtinType(name.text) || declared(name.text))
        throw Failure("Duplicate or reserved type declaration '" + name.text + "'", name.span);
    expect(":");
    const auto baseType = typeIdentifier();
    if (baseType.text != "Radix")
        throw Failure("Enum underlying type must be Radix", baseType.span);
    c.result.symbols.push_back({"Radix", "builtin type", "Storage type", baseType.span});
    expect("<");
    const auto base = typeInteger();
    expect(">");
    if (base < 1 || base > 2147483648LL)
        throw Failure("Enum Radix base must be in 1..2147483648", name.span);
    const int64_t minimum = 0, maximum = base - 1;
    module.enumerations[name.text] = {name.text, minimum, maximum, name.span, exported, {}};
    auto& enumeration = module.enumerations.at(name.text);
    c.result.symbols.push_back({name.text, "enum", "Radix<" + std::to_string(base) + ">", name.span});
    expect("{");
    int64_t next = minimum;
    std::map<std::string, std::pair<std::optional<int64_t>, std::optional<SourceSpan>>> shadowed;
    while (!accept("}")) {
        const auto member = identifier();
        if (enumeration.members.contains(member.text))
            throw Failure("Duplicate enum member '" + member.text + "'", member.span);
        int64_t number = next;
        if (accept("=")) {
            if (module.languageVersion >= 11) {
                number = staticInteger(staticExpression(), member.span);
            } else {
                const bool wrapped = accept("!expr");
                if (wrapped)
                    expect("(");
                const auto pieces = expression();
                if (wrapped)
                    expect(")");
                const auto evaluated = IntegerExpression(pieces, member.span).lower(true, true);
                if (!evaluated.is_number_integer())
                    throw Failure("Enum members require compile-time integer values", member.span);
                number = evaluated.get<int64_t>();
            }
        }
        if (number < minimum || number > maximum)
            throw Failure("Enum member value exceeds its radix bounds", member.span);
        enumeration.members.emplace(member.text, EnumMember{number, member.span, enumeration.members.size()});
        constants[name.text + "." + member.text] = number;
        shadowed[member.text] = {constants.contains(member.text)
                                     ? std::optional<int64_t>(constants.at(member.text))
                                     : std::nullopt,
                                 parameterSources.contains(member.text)
                                     ? std::optional<SourceSpan>(parameterSources.at(member.text))
                                     : std::nullopt};
        constants[member.text] = number;
        parameterSources[member.text] = member.span;
        c.result.symbols.push_back(
            {name.text + "." + member.text, "enum member", std::to_string(number), member.span});
        next = number + 1;
        if (!accept(";") && !accept(",") && peek().text != "}")
            fail("Expected ';', ',' or '}' after enum member");
    }
    accept(";");
    for (const auto& [member, previous] : shadowed) {
        if (previous.first)
            constants[member] = *previous.first;
        else
            constants.erase(member);
        if (previous.second)
            parameterSources[member] = *previous.second;
        else
            parameterSources.erase(member);
    }
}
std::vector<Field> Parser::fieldType(const std::string& name, const SourceSpan& source, Structure& owner,
                                     size_t depth) {
    if (depth > 128)
        throw Failure("Maximum nested type depth exceeded", source);
    if (templateArguments.contains(peek().text) && templateArguments.at(peek().text).kind == "Type") {
        const auto parameter = take();
        c.result.references.push_back({parameter.span, parameterSources.at(parameter.text)});
        auto replacement = lex(parameter.span.file, templateArguments.at(parameter.text).value.get<std::string>());
        for (auto& token : replacement) token.span = parameter.span;
        auto savedTokens = std::move(tokens);
        const auto savedPosition = position;
        tokens = std::move(replacement);
        position = 0;
        const auto savedArguments = templateArguments;
        templateArguments.clear();
        auto fields = fieldType(name, source, owner, depth + 1);
        templateArguments = savedArguments;
        tokens = std::move(savedTokens);
        position = savedPosition;
        return fields;
    }
    const auto type = typeIdentifier();
    Field field;
    field.name = name;
    field.source = source;
    field.kind = type.text;
    if (type.text == "Array") {
        c.result.symbols.push_back({"Array", "builtin type", "Fixed storage array", type.span});
        requireVersion(6, "Structure arrays", type.span);
        expect("<");
        auto elements = fieldType(name + "[0]", source, owner, depth + 1);
        expect(",");
        const auto count = typeInteger();
        expect(">");
        if (count < 1 || count > 10000)
            throw Failure("Array length must be a compile-time integer in 1..10000", type.span);
        if (elements.size() > 100000 / static_cast<size_t>(count))
            throw Failure("Structure expansion exceeds 100000 fields", source);
        // The prototype also records nested type paths. Replicate those paths by value.
        const auto prefix = name + "[0]";
        const auto nested = owner.nestedTypes;
        const auto arrays = owner.arrays;
        const auto arraySources = owner.arraySources;
        std::vector<Field> result;
        result.reserve(elements.size() * static_cast<size_t>(count));
        for (int64_t i = 0; i < count; ++i) {
            const auto element = name + "[" + std::to_string(i) + "]";
            for (auto leaf : elements) {
                leaf.name.replace(0, prefix.size(), element);
                if (leaf.transform.is_array())
                    for (auto& piece : leaf.transform)
                        if (piece.is_object() && piece.value("__jx", "") == "transform_self") {
                            auto path = piece.at("member").get<std::string>();
                            if (path.starts_with(prefix + ".") || path.starts_with(prefix + "["))
                                path.replace(0, prefix.size(), element);
                            piece["member"] = path;
                        }
                leaf.transformReferences.clear();
                result.push_back(std::move(leaf));
            }
            for (const auto& [path, info] : nested)
                if (path == prefix || path.starts_with(prefix + ".") || path.starts_with(prefix + "["))
                    owner.nestedTypes[element + path.substr(prefix.size())] = info;
            for (const auto& [path, info] : arraySources)
                if (path == prefix || path.starts_with(prefix + ".") || path.starts_with(prefix + "["))
                    owner.arraySources[element + path.substr(prefix.size())] = info;
            for (const auto& [path, info] : arrays)
                if (path == prefix || path.starts_with(prefix + ".") || path.starts_with(prefix + "["))
                    owner.arrays[element + path.substr(prefix.size())] = info;
        }
        owner.arrays[name] = count;
        owner.arraySources[name] = source;
        c.result.symbols.push_back(
            {owner.name + "." + name, "field", "Array; " + std::to_string(count) + " elements", source});
        return result;
    }
    if (type.text == "Variant") {
        requireVersion(10, "Variant", type.span);
        expect("<");
        const auto base = typeIdentifier();
        expect(">");
        const auto cases = reflect(base.text, base.span).at("derived");
        const auto& parent = module.structures.at(base.text);
        if (parent.fields.size() != 1 || parent.fields.front().name != "Type" ||
            !parent.fields.front().enumInfo.is_object() || parent.fields.front().min != 0 ||
            parent.fields.front().transform.is_array() || parent.transport == "Binding")
            throw Failure("Variant base must declare only a zero-based enum field named Type", base.span);
        if (cases.empty())
            throw Failure("Variant needs at least one derived structure", base.span);
        auto tag = parent.fields.front();
        tag.name = name + ".Type";
        tag.source = source;
        field.name = name + ".Payload";
        field.kind = "heap";
        field.max = -1;
        std::set<int64_t> tags;
        for (const auto& item : cases) {
            const auto key = item.at("name").get<std::string>();
            const auto& child = module.structures.at(key);
            const auto& members = tag.enumInfo.at("members");
            // Intermediate bases describe shared capabilities without consuming an enum value.
            if (!members.contains(key) && std::any_of(cases.begin(), cases.end(), [&](const Json& item) {
                    const auto& bases = module.structures.at(item.at("name").get<std::string>()).bases;
                    return std::find(bases.begin(), bases.end(), key) != bases.end();
                }))
                continue;
            if (!members.contains(key) || !tags.insert(members.at(key).get<int64_t>()).second)
                throw Failure("Variant needs a distinct Type enum member for '" + key + "'", child.source);
            if (child.transport == "Binding" || child.fields.empty() || child.fields.front().name != "Type")
                throw Failure("Variant cases must inherit the tag and have no Binding transport", child.source);
            auto& fields = field.variants[key];
            for (const auto& leaf : child.fields) {
                if (leaf.name == "Type")
                    continue;
                if ((leaf.kind != "radix" && !textField(leaf) && !arrayField(leaf)) ||
                    !leaf.variants.empty() || leaf.transform.is_array())
                    throw Failure("Variant fields must be numbers, strings or row arrays without transforms", leaf.source);
                fields.push_back(leaf);
            }
        }
        return {tag, field};
    }
    if (type.text == "ResizableArray") {
        requireVersion(10, "ResizableArray", type.span);
        c.result.symbols.push_back({"ResizableArray", "builtin type", "Packet rows sized at runtime", type.span});
        expect("<");
        const auto row = typeIdentifier();
        if (!module.structures.contains(row.text))
            throw Failure("ResizableArray rows must be a structure", row.span);
        const auto& nested = module.structures.at(row.text);
        if (nested.transport == "Binding")
            throw Failure("A Binding transport structure is a whole packet; it cannot be a row", row.span);
        c.result.references.push_back({row.span, nested.source});
        expect(",");
        const auto count = typeInteger();
        expect(">");
        if (count < 1 || count > 10000)
            throw Failure("ResizableArray needs a row limit in 1..10000", type.span);
        for (const auto& leaf : nested.fields) {
            if ((leaf.kind != "radix" && !textField(leaf)) || !leaf.variants.empty())
                throw Failure("ResizableArray rows hold numbers and strings; '" + leaf.name + "' is " + leaf.kind,
                              row.span);
            if (leaf.transform.is_array())
                throw Failure("ResizableArray row fields take no !transform yet; '" + leaf.name + "' has one",
                              row.span);
        }
        field.kind = "array";
        field.max = count;
        field.radix = 1;
        field.rows = nested.fields;
        return {field};
    }
    if (type.text == "Radix") {
        expect("<");
        const auto base = typeInteger();
        expect(">");
        if (base < 1 || base > 2147483648LL)
            throw Failure("Radix base must be in 1..2147483648 so decoded values fit signed int32",
                          type.span);
        field.min = 0;
        field.max = base - 1;
        field.radix = static_cast<uint64_t>(base);
        field.kind = "radix";
    } else if (type.text == "Boolean") {
        requireVersion(6, "Boolean alias", type.span);
        field.min = 0;
        field.max = 1;
        field.radix = 2;
        field.kind = "radix";
    } else if (module.enumerations.contains(type.text)) {
        requireVersion(6, "Enum fields", type.span);
        const auto& enumeration = module.enumerations.at(type.text);
        field.min = enumeration.min;
        field.max = enumeration.max;
        field.radix = static_cast<uint64_t>(field.max - field.min) + 1;
        field.enumInfo = {{"name", enumeration.name}, {"members", Json::object()}};
        for (const auto& [member, data] : enumeration.members)
            field.enumInfo["members"][member] = data.value;
        c.result.references.push_back({type.span, enumeration.source});
        field.kind = "radix";
    } else if (type.text == "ConstantString" || type.text == "ResizableString") {
        requireVersion(9, type.text, type.span);
        field.kind = type.text == "ConstantString" ? "string" : "heap";
        field.max = -1;
        if (accept("<")) {
            field.max = typeInteger();
            expect(">");
            if (field.max < 1 || field.max > int64_t(FrameCeiling))
                throw Failure(type.text + " byte count must be in 1.." + std::to_string(FrameCeiling), type.span);
        } else if (type.text == "ConstantString")
            throw Failure("ConstantString<N> needs its byte count", type.span);
        field.radix = 1;
        c.result.symbols.push_back({type.text, "builtin type", "Binding transport text", type.span});
        return {field};
    } else if (module.structures.contains(type.text)) {
        requireVersion(5, "Nested structures", type.span);
        const auto& nested = module.structures.at(type.text);
        if (nested.transport == "Binding")
            throw Failure("A Binding transport structure is a whole frame; embed its sections instead", type.span);
        c.result.references.push_back({type.span, nested.source});
        owner.nestedTypes[name] = {type.text, source};
        for (const auto& [path, info] : nested.nestedTypes)
            owner.nestedTypes[name + "." + path] = info;
        for (const auto& [path, info] : nested.arrays)
            owner.arrays[name + "." + path] = info;
        for (const auto& [path, info] : nested.arraySources)
            owner.arraySources[name + "." + path] = info;
        auto leaves = nested.fields;
        for (auto& leaf : leaves) {
            leaf.name = name + "." + leaf.name;
            if (leaf.transform.is_array())
                for (auto& piece : leaf.transform)
                    if (piece.is_object() && piece.value("__jx", "") == "transform_self")
                        piece["member"] = name + "." + piece.at("member").get<std::string>();
            leaf.transformReferences.clear();
            if (std::count(leaf.name.begin(), leaf.name.end(), '.') > 128)
                throw Failure("Maximum nested structure depth exceeded", source);
        }
        return leaves;
    } else if (type.text != "ItemSlot")
        throw Failure("Unknown field type '" + type.text + "'", type.span);
    c.result.symbols.push_back({type.text, "builtin type", "Storage type", type.span});
    return {field};
}
void Parser::structure(bool exported) {
    auto name = identifier();
    Structure s;
    s.name = name.text;
    s.source = name.span;
    s.exported = exported;
    if (builtinType(name.text) || module.builtinAliases.contains(name.text))
        throw Failure("Reserved type name", name.span);
    std::map<std::string, size_t> fieldSymbols;
    std::set<std::string> memberNames;
    if (accept("!inherit")) {
        const bool wrapped = accept("(");
        std::set<std::string> ancestors;
        std::map<std::string, std::string> owners;
        do {
            const auto parent = typeIdentifier();
            if (!module.structures.contains(parent.text))
                throw Failure("Unknown base structure '" + parent.text + "'", parent.span);
            const auto& base = module.structures.at(parent.text);
            if (base.explicitTransport)
                throw Failure("Inherit a data structure before transport is attached", parent.span);
            c.result.references.push_back({parent.span, base.source});
            if (ancestors.insert(parent.text).second)
                s.bases.push_back(parent.text);
            for (const auto& ancestor : base.bases)
                if (ancestors.insert(ancestor).second)
                    s.bases.push_back(ancestor);
            // Merge a diamond by declaration identity, never by matching field types.
            std::set<std::string> added;
            for (auto member : base.members) {
                const auto key = member.at("name").get<std::string>();
                const auto owner = member.at("owner").get<std::string>();
                if (!memberNames.insert(key).second) {
                    if (owners.at(key) != owner)
                        throw Failure("Ambiguous inherited member '" + key + "' from " +
                                          owners.at(key) + " and " + owner, parent.span);
                    continue;
                }
                owners[key] = owner;
                added.insert(key);
                member["index"] = s.members.size();
                s.members.push_back(std::move(member));
            }
            for (const auto& leaf : base.fields)
                if (added.contains(leaf.name.substr(0, leaf.name.find_first_of(".["))))
                    s.fields.push_back(leaf);
            s.nestedTypes.insert(base.nestedTypes.begin(), base.nestedTypes.end());
            s.arrays.insert(base.arrays.begin(), base.arrays.end());
            s.arraySources.insert(base.arraySources.begin(), base.arraySources.end());
        } while (wrapped && accept(","));
        if (wrapped)
            expect(")");
        for (auto& field : s.fields) {
            field.slot = 0;
            field.multiplier = 1;
            if (!field.explicitCollection)
                field.collection.clear();
            fieldSymbols[field.name] = c.result.symbols.size();
            c.result.symbols.push_back({s.name + "." + field.name, "field", field.kind, field.source});
        }
    }
    expect("{");
    while (!accept("}")) {
        auto member = identifier();
        if (!memberNames.insert(member.text).second)
            throw Failure("Duplicate member '" + member.text + "'", member.span);
        Field f;
        f.name = member.text;
        f.source = member.span;
        expect(":");
        const auto startType = position;
        const auto type = memberName().text;
        position = startType;
        auto leaves = fieldType(f.name, f.source, s);
        Json descriptor = {{"name", f.name}, {"type", type}, {"owner", s.name}, {"index", s.members.size()}};
        if (s.arrays.contains(f.name))
            descriptor["length"] = s.arrays.at(f.name);
        s.members.push_back(std::move(descriptor));
        auto publish = [&](const std::string& path, const std::string& detail, const SourceSpan& source) {
            if (!fieldSymbols.contains(path)) {
                fieldSymbols[path] = c.result.symbols.size();
                c.result.symbols.push_back({s.name + "." + path, "field", detail, source});
            }
        };
        for (const auto& [path, info] : s.nestedTypes)
            publish(path, info.first + "; embedded structure", info.second);
        for (const auto& leaf : leaves)
            publish(leaf.name, leaf.kind == "radix" ? "Radix<" + std::to_string(leaf.radix) + ">" : leaf.kind,
                    leaf.source);
        std::set<std::string> modifiers;
        while (accept(",")) {
            auto modifier = identifier();
            if (!modifiers.insert(modifier.text).second)
                throw Failure("Duplicate modifier", modifier.span);
            expect("(");
            if (modifier.text == "collection") {
                f.collection = string();
                f.explicitCollection = true;
            } else if (modifier.text == "scope")
                f.scope = identifier().text;
            else if (modifier.text == "condition")
                f.condition = identifier().text;
            else
                throw Failure("Unknown field modifier", modifier.span);
            expect(")");
        }
        if (accept("!transform")) {
            requireVersion(6, "Field transforms", tokens[position - 1].span);
            if (leaves.size() != 1 || leaves.front().name != f.name || leaves.front().kind != "radix")
                throw Failure("!transform requires a numeric leaf field", f.source);
            expect("(");
            transformActive = true;
            transformReferences.clear();
            if (peek().text == "+" || peek().text == "-" || peek().text == "*" || peek().text == "/") {
                const auto operation = take();
                leaves.front().transform =
                    Json::array({Json{{"__jx", "transform_parameter"}}, operation.text, "("});
                for (const auto& token : expression())
                    leaves.front().transform.push_back(token);
                leaves.front().transform.push_back(")");
                expect(")");
            } else {
                const auto parameter = identifier();
                expect("-");
                expect(">");
                expect("!expr");
                expect("(");
                transformParameter = parameter;
                c.result.symbols.push_back(
                    {parameter.text, "transform parameter", "Decoded field value", parameter.span});
                leaves.front().transform = expression();
                transformParameter.reset();
                expect(")");
                expect(")");
            }
            transformActive = false;
            leaves.front().transformReferences = std::move(transformReferences);
            for (const auto& token : leaves.front().transform)
                if (token.is_object() && token.value("__jx", "") != "transform_parameter" &&
                    token.value("__jx", "") != "transform_self")
                    throw Failure("!transform accepts its value parameter, this fields, constants and "
                                  "literals; external "
                                  "references are not supported",
                                  f.source);
        }
        expect(";");
        if (f.scope != "collection" && f.scope != "global")
            throw Failure("Supported source scopes: collection, global", f.source);
        static const std::set<std::string> conditions{
            "always", "once", "visible", "always_when_visible", "visibility_changed", "none"};
        if (!conditions.contains(f.condition))
            throw Failure("Unknown binding condition", f.source);
        for (auto& leaf : leaves) {
            if (modifiers.contains("collection")) {
                leaf.collection = f.collection;
                leaf.explicitCollection = true;
            } else if (!leaf.explicitCollection)
                leaf.collection.clear();
            if (modifiers.contains("scope"))
                leaf.scope = f.scope;
            if (modifiers.contains("condition"))
                leaf.condition = f.condition;
            s.fields.push_back(std::move(leaf));
            if (s.fields.size() > 100000)
                throw Failure("Structure expansion exceeds 100000 fields", f.source);
        }
    }
    bool frameHeaps = false, frameRecords = false;
    while (peek().text == "!collection" || peek().text == "!pack_aggressive" ||
           peek().text == "!aggressive" || peek().text == "!pack_sequential_radixes" || peek().text == "!transport") {
        auto modifier = take();
        if (modifier.text == "!transport") {
            requireVersion(9, "!transport", modifier.span);
            if (s.explicitTransport)
                throw Failure("Duplicate !transport", modifier.span);
            expect("(");
            const auto kind = identifier();
            if (kind.text != "ItemSlot" && kind.text != "Binding")
                throw Failure("!transport takes ItemSlot or Binding", kind.span);
            s.transport = kind.text;
            s.explicitTransport = true;
            if (kind.text == "Binding") {
                expect(",");
                const auto binding = peek();
                s.binding = string();
                if (!s.binding.starts_with('#') || s.binding.size() < 2 ||
                    s.binding.find_first_of(" '()") != std::string::npos)
                    throw Failure("!transport(Binding, ...) takes a global binding name such as \"#hud_subtitle_text_string\"",
                                  binding.span);
                if (accept(",")) {
                    requireVersion(10, "FrameHeaps", modifier.span);
                    const auto mode = identifier();
                    frameRecords = mode.text == "FrameRecords";
                    if (mode.text != "FrameHeaps" && !frameRecords)
                        throw Failure("Expected FrameHeaps or FrameRecords as the Binding packet mode", mode.span);
                    frameHeaps = true;
                }
            } else if (accept(",")) {
                s.collection = string();
                s.explicitCollection = true;
            }
            expect(")");
        } else if (modifier.text == "!collection") {
            if (module.languageVersion >= 9)
                throw Failure("Language 9 replaces !collection(\"name\") with !transport(ItemSlot, \"name\")",
                              modifier.span);
            expect("(");
            s.collection = string();
            s.explicitCollection = true;
            expect(")");
        } else
            s.aggressive = modifier.text == "!pack_aggressive" || modifier.text == "!aggressive";
    }
    accept(";");
    validateTransforms(s);
    const bool text = std::any_of(s.fields.begin(), s.fields.end(), [](const Field& f) { return textField(f) || arrayField(f); });
    if (s.transport == "Binding") {
        if (s.aggressive)
            throw Failure("Packing modifiers do not apply to a Binding transport", s.source);
        for (const auto& f : s.fields) {
            if (f.kind == "ItemSlot")
                throw Failure("ItemSlot fields cannot travel in a Binding transport", f.source);
            if (f.explicitCollection || f.scope != "collection" || f.condition != "always")
                throw Failure("Field collection, scope and condition modifiers do not apply to a Binding transport",
                              f.source);
        }
        if (module.languageVersion >= 10)
            packetLayout(s, module.languageVersion, frameHeaps, frameRecords);
        else
            frameLayout(s);
    } else if (text && s.explicitTransport)
        throw Failure("Text fields need !transport(Binding, ...); the item-slot bus carries numbers", s.source);
    else if (!text)
        pack(s); // A text section without its own transport is laid out by the frame that embeds it.
    if (declared(s.name))
        throw Failure("Duplicate structure '" + s.name + "'", s.source);
    c.result.symbols.push_back({s.name, "structure",
                                s.transport == "Binding" ? std::to_string(s.slots) + "-byte frame in " + s.binding
                                                         : std::to_string(s.slots) + " slots",
                                s.source});
    for (auto& f : s.fields)
        c.result.symbols[fieldSymbols.at(f.name)] = {
            s.name + "." + f.name, "field",
            (f.enumInfo.is_object() ? f.enumInfo["name"].get<std::string>() + "; " : "") +
                (f.kind == "radix"
                     ? "Radix<" + std::to_string(f.radix) + ">; values 0.." + std::to_string(f.max)
                     : f.kind) +
                "; collection " + f.collection + "; scope " + f.scope + "; condition " + f.condition +
                "; slot offset " + std::to_string(f.slot) + "; multiplier " + std::to_string(f.multiplier),
            f.source};
    structureOrder.push_back(s.name);
    module.structures[s.name] = std::move(s);
}
Json Parser::transformSelf() {
    const auto context = expect("this");
    requireVersion(7, "Structure self references in transforms", context.span);
    c.result.symbols.push_back(
        {"this", "transform self", "Current lexical structure instance", context.span});
    expect(".");
    std::string path;
    for (;;) {
        const auto member = identifier();
        if (!path.empty())
            path += ".";
        path += member.text;
        transformReferences.emplace_back(member.span, path);
        while (accept("[")) {
            const auto source = peek().span;
            const auto parts = expression();
            const auto index = IntegerExpression(parts, source).lower(true, true);
            if (!index.is_number_integer() || index.get<int64_t>() < 0)
                throw Failure("Transform structure array indices must be nonnegative compile-time integers",
                              source);
            path += "[" + std::to_string(index.get<int64_t>()) + "]";
            expect("]");
        }
        if (!accept("."))
            break;
    }
    return {{"__jx", "transform_self"}, {"member", path}};
}
void Parser::validateTransforms(const Structure& structure) {
    std::map<std::string, const Field*> fields;
    for (const auto& field : structure.fields)
        fields[field.name] = &field;
    for (const auto& field : structure.fields) {
        for (const auto& [source, path] : field.transformReferences) {
            if (fields.contains(path))
                c.result.references.push_back({source, fields.at(path)->source});
            else if (structure.nestedTypes.contains(path))
                c.result.references.push_back({source, structure.nestedTypes.at(path).second});
            else if (structure.arraySources.contains(path))
                c.result.references.push_back({source, structure.arraySources.at(path)});
        }
        if (!field.transform.is_array())
            continue;
        for (const auto& piece : field.transform) {
            if (!piece.is_object() || piece.value("__jx", "") != "transform_self")
                continue;
            const auto path = piece.at("member").get<std::string>();
            auto source = field.source;
            for (const auto& [span, used] : field.transformReferences)
                if (path == used || path.starts_with(used + "["))
                    source = span;
            if (!fields.contains(path))
                throw Failure("Unknown numeric transform field 'this." + path + "'", source);
            if (fields.at(path)->kind != "radix")
                throw Failure("Transform self reference requires a numeric leaf: this." + path, source);
        }
    }
    std::map<std::string, int> states;
    std::map<std::string, size_t> depths;
    std::function<size_t(const Field&, size_t)> visit = [&](const Field& field,
                                                            size_t activeDepth) -> size_t {
        if (activeDepth > 128)
            throw Failure("Maximum transform dependency depth exceeded", field.source);
        if (states[field.name] == 1)
            throw Failure("Circular transform dependency at '" + field.name + "'", field.source);
        if (states[field.name] == 2)
            return depths.at(field.name);
        states[field.name] = 1;
        size_t depth = 0;
        if (field.transform.is_array())
            for (const auto& piece : field.transform)
                if (piece.is_object() && piece.value("__jx", "") == "transform_self")
                    depth = std::max(
                        depth, 1 + visit(*fields.at(piece.at("member").get<std::string>()), activeDepth + 1));
        if (depth > 128)
            throw Failure("Maximum transform dependency depth exceeded", field.source);
        states[field.name] = 2;
        return depths[field.name] = depth;
    };
    for (const auto& field : structure.fields)
        visit(field, 0);
}
int64_t Parser::typeInteger() {
    const auto source = peek().span;
    if (module.languageVersion >= 11)
        return staticInteger(staticExpression(), source);
    const auto start = position;
    const bool wrapped = accept("!expr");
    if (wrapped)
        expect("(");
    // '>' closes the type argument instead of becoming a comparison operator.
    auto parts = expression(wrapped ? 0 : 4);
    if (wrapped)
        expect(")");
    if (!simpleInteger(start, position))
        requireVersion(5, "Radix type-parameter expressions", source);
    const auto result = IntegerExpression(parts, source).lower(true, true);
    if (!result.is_number_integer())
        throw Failure("Type parameters require compile-time integer arithmetic using earlier constants",
                      source);
    return result.get<int64_t>();
}
Token Parser::useType() {
    auto type = identifier();
    if (templateArguments.contains(type.text)) {
        const auto& argument = templateArguments.at(type.text);
        if (argument.kind != "Type")
            throw Failure("!use requires a structure Type parameter", type.span);
        c.result.references.push_back({type.span, parameterSources.at(type.text)});
        type.text = argument.value.get<std::string>();
        if (!module.structures.contains(type.text))
            throw Failure("!use requires a structure type; use !sizeof<T> for other storage types", type.span);
    }
    return type;
}
Parser::TemplateArgument Parser::templateArgument(const TemplateParameter& parameter,
                                                 const std::string& text, const SourceSpan& source) {
    if (templateArgumentDepth >= 128)
        throw Failure("Maximum template argument depth exceeded", source);
    struct DepthGuard {
        size_t& depth;
        explicit DepthGuard(size_t& value) : depth(value) { ++depth; }
        ~DepthGuard() { --depth; }
    } guard(templateArgumentDepth);
    TemplateArgument argument{parameter.kind, nullptr};
    if (templateArguments.contains(text)) {
        argument = templateArguments.at(text);
        c.result.references.push_back({source, parameterSources.at(text)});
        const bool numeric = (parameter.kind == "Integer" || parameter.kind == "Radix") &&
                             argument.value.is_number_integer();
        if (argument.kind != parameter.kind && !numeric)
            throw Failure("Template argument requires " + parameter.kind + ", received " + argument.kind, source);
        if (parameter.kind == "Instance") {
            if (argument.value.at("structure") != parameter.structure)
                throw Failure("Instance argument requires Instance<" + parameter.structure + ">, received Instance<" +
                                  argument.value.at("structure").get<std::string>() + ">",
                              source);
            argument.value = {{"forward", argument.value.at("variable")}, {"source", spanJson(source)}};
        }
        argument.kind = parameter.kind;
    } else if (parameter.kind == "Instance") {
        if (!validIdentifier(text))
            throw Failure("Instance template argument requires the name of an ancestor's !use instance", source);
        argument.value = {{"instance", text}, {"source", spanJson(source)}};
    } else if (module.languageVersion >= 11 && (parameter.kind == "String" || parameter.kind == "Boolean") &&
               staticVariable(text.substr(0, text.find_first_of(".[ ?")))) {
        auto savedTokens = std::exchange(tokens, lex(source.file, text, true));
        const auto savedPosition = std::exchange(position, 0);
        argument.value = staticValue();
        const bool complete = peek().text.empty();
        tokens = std::move(savedTokens);
        position = savedPosition;
        if (!complete ||
            !(parameter.kind == "String" ? argument.value.is_string() : argument.value.is_boolean()))
            throw Failure("Template argument requires a static " + parameter.kind, source);
    } else if (parameter.kind == "String") {
        argument.value = Json::parse(text, nullptr, false);
        if (!argument.value.is_string())
            throw Failure("String template argument requires a quoted string", source);
    } else if (parameter.kind == "Boolean") {
        if (text != "true" && text != "false")
            throw Failure("Boolean template argument requires true or false", source);
        argument.value = text == "true";
    } else if (parameter.kind == "Control") {
        // Native controls may be external. Only locally authored template references are specialized.
        static const std::regex control("[A-Za-z_][A-Za-z_0-9]*(\\.[A-Za-z_][A-Za-z_0-9]*)?(<.*>)?");
        if (!std::regex_match(text, control) || text == "true" || text == "false" || text == "null")
            throw Failure("Control template argument requires a control reference", source);
        auto outer = std::move(pendingInstanceArguments);
        pendingInstanceArguments = Json::array();
        argument.value = specializeKey("_@" + text, source).substr(2);
        const bool nested = !pendingInstanceArguments.empty();
        pendingInstanceArguments = std::move(outer);
        if (nested)
            throw Failure("Control template arguments cannot pass Instance arguments", source);
    } else {
        auto savedTokens = std::move(tokens);
        const auto savedPosition = position;
        tokens = lex(source.file, text, module.languageVersion >= 11);
        for (auto& token : tokens) {
            token.span.begin += source.begin;
            token.span.end += source.begin;
        }
        position = 0;
        if (parameter.kind == "Type") {
            Structure storage;
            storage.fields = fieldType("value", source, storage);
            // Canonicalize aliases/constants and forwarded types before leaving the caller's scope.
            std::string canonical;
            for (const auto& token : tokens) {
                if (templateArguments.contains(token.text) && templateArguments.at(token.text).kind == "Type")
                    canonical += templateArguments.at(token.text).value.get<std::string>();
                else if (module.builtinAliases.contains(token.text))
                    canonical += module.builtinAliases.at(token.text).target;
                else if (constants.contains(token.text))
                    canonical += std::to_string(constants.at(token.text));
                else canonical += token.text;
            }
            argument.value = canonical;
        } else {
            if (module.enumerations.contains(parameter.kind) && peek().text != parameter.kind &&
                module.enumerations.contains(peek().text))
                throw Failure("Template enum argument requires " + parameter.kind, source);
            argument.value = integer();
        }
        if (!peek().text.empty())
            throw Failure("Unexpected token in " + parameter.kind + " template argument", peek().span);
        tokens = std::move(savedTokens);
        position = savedPosition;
    }
    if (parameter.kind == "Radix") {
        const auto number = argument.value.get<int64_t>();
        if (number < 0 || number >= parameter.radix)
            throw Failure("Template argument outside Radix<" + std::to_string(parameter.radix) + ">", source);
    } else if (module.enumerations.contains(parameter.kind)) {
        const auto& members = module.enumerations.at(parameter.kind).members;
        const auto number = argument.value.get<int64_t>();
        if (std::none_of(members.begin(), members.end(), [&](const auto& member) { return member.second.value == number; }))
            throw Failure("Template argument is not a member of " + parameter.kind, source);
    }
    return argument;
}

std::string Parser::controlTemplate(const SelectionGroup* group) {
    const auto start = position;
    const auto directive = peek();
    const bool templated = !group || peek().text == "!template";
    if (templated) {
        expect("!template");
        expect("<");
    }
    ControlTemplate declaration;
    std::set<std::string> names;
    if (templated && group && accept(".")) {
        expect(".");
        expect(".");
        TemplateParameter pack;
        static_cast<Token&>(pack) = identifier();
        pack.kind = "Pack";
        declaration.parameters.push_back(pack);
        expect(">");
    } else if (templated && !accept(">")) {
        do {
            const auto type = typeIdentifier();
            if (type.text != "Integer")
                requireVersion(8, "Typed template parameters", type.span);
            TemplateParameter parameter;
            parameter.kind = type.text;
            if (type.text == "Radix") {
                expect("<");
                parameter.radix = typeInteger();
                expect(">");
                if (parameter.radix < 1 || parameter.radix > 2147483648LL)
                    throw Failure("Radix base must be in 1..2147483648", type.span);
            } else if (type.text == "Instance") {
                requireVersion(9, "Instance template parameters", type.span);
                expect("<");
                const auto structure = typeIdentifier();
                expect(">");
                if (!module.structures.contains(structure.text))
                    throw Failure("Instance requires a structure type", structure.span);
                c.result.references.push_back({structure.span, module.structures.at(structure.text).source});
                parameter.structure = structure.text;
            } else if (module.enumerations.contains(type.text)) {
                c.result.references.push_back({type.span, module.enumerations.at(type.text).source});
            } else if (type.text != "Integer" && type.text != "Boolean" && type.text != "String" &&
                       type.text != "Control" && type.text != "Type" && type.text != "Instance")
                throw Failure("Unknown template parameter type: " + type.text, type.span);
            if (!module.enumerations.contains(type.text))
                c.result.symbols.push_back({type.text, "builtin type", "Compile-time parameter type", type.span});
            static_cast<Token&>(parameter) = identifier();
            if (!names.insert(parameter.text).second)
                throw Failure("Duplicate template parameter", parameter.span);
            declaration.parameters.push_back(parameter);
        } while (accept(","));
        expect(">");
    }
    while (peek().text == "!requires") {
        requireVersion(9, "!requires", peek().span);
        pendingTemplateRequirements.push_back(position);
        position = skipDirective(position);
    }
    auto key = take();
    if (!key.text.starts_with('"'))
        throw Failure("Expected control declaration after !template", key.span);
    declaration.key = Json::parse(key.text).get<std::string>();
    if (group && !group->pack.empty()) {
        const auto end = declaration.key.find('@');
        const auto name = declaration.key.substr(0, end);
        const auto marker = "<" + group->pack + ">";
        if (!name.ends_with(marker))
            throw Failure("Selected control name must forward " + marker, key.span);
        declaration.key.erase(name.size() - marker.size(), marker.size());
    }
    const auto name = declaration.key.substr(0, declaration.key.find('@'));
    if (!validIdentifier(name))
        throw Failure("Template control name must be an identifier", key.span);
    expect(":");
    if (peek().text != "{")
        fail("Template control body must be an object");
    declaration.body = position;
    int nesting = 0;
    do {
        const auto token = take();
        if (token.text.empty())
            throw Failure("Unterminated template control", directive.span);
        if (token.text == "{")
            ++nesting;
        if (token.text == "}")
            --nesting;
    } while (nesting > 0);
    declaration.end = position;
    declaration.keySource = key.span;
    declaration.source = {key.span.file, key.span.begin + 1, key.span.begin + 1 + name.size()};
    declaration.constants = constants;
    if (templates.contains(name))
        throw Failure("Duplicate template control: " + name, key.span);
    c.result.symbols.push_back({name, "template",
                                std::to_string(declaration.parameters.size()) + " typed parameters",
                                declaration.source});
    for (const auto& parameter : declaration.parameters)
        c.result.symbols.push_back(
            {name + "." + parameter.text, "template parameter", parameter.kind, parameter.span});
    // Index authored parameter uses before expansion, including unused templates.
    for (const auto& parameter : declaration.parameters) {
        for (size_t i = declaration.body - 2; i < declaration.end; ++i) {
            const auto& token = tokens[i];
            if (token.text == parameter.text) {
                if (i > 0 && tokens[i - 1].text == "!for")
                    throw Failure("Loop index cannot shadow a template parameter", token.span);
                c.result.references.push_back({token.span, parameter.span});
            } else if (token.text.starts_with('"')) {
                const auto controlMarker = "@" + parameter.text + "\"";
                const auto controlAt = token.text.find(controlMarker);
                if (parameter.kind == "Control" && controlAt != std::string::npos)
                    c.result.references.push_back({{token.span.file, token.span.begin + controlAt + 1,
                        token.span.begin + controlAt + 1 + parameter.text.size()}, parameter.span});
                for (const auto& marker : {"${" + parameter.text + "}", "<" + parameter.text + ">"}) {
                    size_t cursor = 0;
                    while ((cursor = token.text.find(marker, cursor)) != std::string::npos) {
                        const auto begin = token.span.begin + cursor + (marker.starts_with("${") ? 2 : 1);
                        c.result.references.push_back(
                            {{token.span.file, begin, begin + parameter.text.size()}, parameter.span});
                        cursor += marker.size();
                    }
                }
            }
        }
    }
    templateEnds[start] = position;
    declaration.requirements = std::move(pendingTemplateRequirements);
    pendingTemplateRequirements.clear();
    templates.emplace(name, std::move(declaration));
    return name;
}
void Parser::selectionGroup() {
    const auto begin = position;
    expect("!select_group");
    expect("<");
    const auto type = typeIdentifier();
    expect(">");
    if (!module.enumerations.contains(type.text))
        throw Failure("Selection group requires an enum", type.span);
    const auto& enumeration = module.enumerations.at(type.text);
    c.result.references.push_back({type.span, enumeration.source});
    const auto name = identifier();
    auto [it, inserted] = selectionGroups.emplace(name.text, SelectionGroup{type, name.span, {}, {}});
    if (!inserted)
        throw Failure("Duplicate selection group '" + name.text + "'", name.span);
    auto& group = it->second;
    c.result.symbols.push_back({name.text, "selection group", type.text, name.span});
    if (accept("!templated_as")) {
        expect("<");
        expect(".");
        expect(".");
        expect(".");
        group.pack = identifier().text;
        expect(">");
    }
    expect("[");
    while (!accept("]")) {
        expect("!select_as");
        expect("<");
        if (peek().text != type.text)
            fail("Selection requires a member of " + type.text);
        const auto member = constantToken();
        const auto tag = constants.at(member.text);
        expect(">");
        if (group.controls.contains(tag))
            throw Failure("Duplicate selection for " + member.text, member.span);
        const auto control = controlTemplate(&group);
        if (group.pack.empty() && !templates.at(control).parameters.empty())
            throw Failure("Template arguments require !templated_as", member.span);
        group.controls.emplace(tag, control);
        if (accept("]"))
            break;
        expect(",");
    }
    expect(";");
    templateEnds[begin] = position;
}

Json Parser::insertControl(const std::string& path) {
    const auto start = expect("!insert_control");
    if (!path.substr(0, path.rfind('/')).ends_with("/controls"))
        throw Failure("!insert_control belongs in a controls array", start.span);
    expect("(");
    expect("!select_from");
    expect("<");
    const auto name = identifier();
    const auto found = selectionGroups.find(name.text);
    if (found == selectionGroups.end())
        throw Failure("Unknown selection group '" + name.text + "'", name.span);
    const auto& group = found->second;
    c.result.references.push_back({name.span, group.source});

    // The trailing enum value selects the signature. Keep the caller's tokens
    // intact until we know how each argument should be interpreted.
    std::vector<std::pair<size_t, size_t>> ranges;
    while (accept(",")) {
        const auto begin = position;
        int nesting = 0;
        while (nesting || (peek().text != "," && peek().text != ">")) {
            if (peek().text.empty())
                fail("Unterminated selection arguments");
            const auto token = take();
            if (token.text == "<" || token.text == "(" || token.text == "[")
                ++nesting;
            if (token.text == ">" || token.text == ")" || token.text == "]")
                --nesting;
            if (nesting < 0)
                throw Failure("Unbalanced selection argument", token.span);
        }
        if (begin == position)
            fail("Expected a selection argument");
        ranges.emplace_back(begin, position);
    }
    expect(">");
    expect("(");
    const auto key = peek();
    std::string type;
    if (module.enumerations.contains(key.text))
        type = key.text;
    else if (templateArguments.contains(key.text))
        type = templateArguments.at(key.text).kind;
    const auto tag = staticValue(0, &type);
    expect(")");
    expect(")");
    if (type != group.type.text || !tag.is_number_integer())
        throw Failure("Selection requires a static member of " + group.type.text, key.span);
    const auto selected = group.controls.find(tag.get<int64_t>());
    if (selected == group.controls.end())
        throw Failure("No selection in " + name.text + " for " + type + " value " + tag.dump(), key.span);
    const auto& control = selected->second;
    const auto& parameters = templates.at(control).parameters;
    const bool pack = parameters.size() == 1 && parameters.front().kind == "Pack";
    if (!pack && parameters.size() != ranges.size())
        throw Failure("Template argument count mismatch for " + control, name.span);

    const auto resume = position;
    std::vector<TemplateArgument> arguments;
    Json values = Json::array();
    for (const auto& [begin, end] : ranges) {
        if (pack) {
            position = begin;
            values.push_back(staticValue());
            if (position != end)
                fail("Expected a static selection argument");
        } else {
            auto span = tokens[begin].span;
            span.end = tokens[end - 1].span.end;
            std::string text;
            for (auto i = begin; i < end; ++i)
                text += tokens[i].text;
            arguments.push_back(templateArgument(parameters[arguments.size()], text, span));
        }
    }
    if (pack)
        arguments.push_back({"Pack", std::move(values)});
    position = resume;
    const auto base = specialize(control, arguments, name.span);
    const auto instance = control + "@" + (currentNamespace.empty() ? "" : currentNamespace + ".") + base;
    const auto site = path + "/" + pointerKey(instance);
    module.declarations[site] = start.span;
    if (!pendingInstanceArguments.empty()) {
        module.instanceArguments[site] = std::move(pendingInstanceArguments);
        pendingInstanceArguments = Json::array();
    }
    return Json{{instance, Json::object()}};
}

void Parser::discoverTemplates() {
    const auto saved = position;
    int nesting = 0;
    pendingTemplateRequirements.clear();
    for (; position < tokens.size() && !peek().text.empty(); ++position) {
        if (nesting == 1 && peek().text == "!requires") {
            pendingTemplateRequirements.push_back(position);
            position = skipDirective(position) - 1;
            continue;
        }
        if (nesting == 1 && peek().text == "!select_group") {
            selectionGroup();
            --position;
            continue;
        }
        if (nesting == 1 && peek().text == "!template") {
            controlTemplate();
            --position;
            continue;
        }
        if (nesting == 1 && peek().text.starts_with('"'))
            pendingTemplateRequirements.clear();
        if (nesting == 1 && peek().text == "\"namespace\"" && position + 2 < tokens.size() &&
            tokens[position + 1].text == ":" && tokens[position + 2].text.starts_with('"'))
            currentNamespace = Json::parse(tokens[position + 2].text).get<std::string>();
        if (peek().text == "{")
            ++nesting;
        if (peek().text == "}" && --nesting == 0)
            break;
    }
    position = saved;
}
std::string Parser::specializeKey(std::string key, const SourceSpan& source) {
    const auto at = key.find('@');
    if (at == std::string::npos)
        return key;
    auto reference = key.substr(at + 1);
    if (templateArguments.contains(reference)) {
        const auto& argument = templateArguments.at(reference);
        if (argument.kind != "Control")
            throw Failure("Control inheritance requires a Control parameter", source);
        c.result.references.push_back({{source.file, source.begin + at + 2,
            source.begin + at + 2 + reference.size()}, parameterSources.at(reference)});
        reference = argument.value.get<std::string>();
        key = key.substr(0, at + 1) + reference;
    }
    // Lexing and definition expansion retain source order (expanded tokens may share a span).
    auto original =
        std::lower_bound(tokens.begin(), tokens.end(), source.begin,
                         [](const Token& token, size_t begin) { return token.span.begin < begin; });
    if (original != tokens.end() && original->span.begin != source.begin)
        original = tokens.end();
    const auto rawAt = original == tokens.end() ? at + 1 : original->text.find('@');
    const auto referenceBegin = source.begin + rawAt + 1;
    const auto angle = reference.find('<');
    if (angle == std::string::npos) {
        auto name = reference;
        if (name.starts_with(currentNamespace + "."))
            name.erase(0, currentNamespace.size() + 1);
        if (templates.contains(name))
            throw Failure("Template control requires explicit <...> arguments: " + name, source);
        return key;
    }
    if (!reference.ends_with('>'))
        throw Failure("Unterminated template arguments", source);
    auto name = reference.substr(0, angle);
    const auto dot = name.find('.');
    std::string prefix;
    if (const auto imported = importedTemplates.find(name);
        imported != importedTemplates.end() && (dot != std::string::npos || !templates.contains(name)))
        return importedInstantiation(key, at, name, imported->second,
                                     reference.substr(angle + 1, reference.size() - angle - 2),
                                     referenceBegin + angle + 1, source);
    if (dot != std::string::npos) {
        if (name.substr(0, dot) != currentNamespace)
            throw Failure("Template must belong to this document's namespace; import it with !import", source);
        prefix = name.substr(0, dot + 1);
        name.erase(0, dot + 1);
    }
    auto argumentsText = reference.substr(angle + 1, reference.size() - angle - 2);
    if (!templates.contains(name))
        throw Failure("Unknown template control: " + name, source);
    const auto& parameters = templates.at(name).parameters;
    const auto argumentTokens = lex(source.file, argumentsText, true);
    std::vector<TemplateArgument> arguments;
    size_t start = 0;
    int nesting = 0;
    for (size_t i = 0; i < argumentTokens.size(); ++i) {
        const auto& token = argumentTokens[i];
        if ((token.text == "," && nesting == 0) || token.text.empty()) {
            if (i == start && token.text.empty() && arguments.empty() && i == 0)
                break;
            if (i == start || arguments.size() >= parameters.size())
                throw Failure("Template argument count mismatch for " + name, source);
            const auto begin = argumentTokens[start].span.begin;
            const auto end = argumentTokens[i - 1].span.end;
            const auto base = referenceBegin + angle + 1;
            const auto text = i == start + 1 ? argumentTokens[start].text : argumentsText.substr(begin, end - begin);
            arguments.push_back(templateArgument(parameters[arguments.size()], text,
                {source.file, base + begin, base + end}));
            start = i + 1;
        } else if (token.text == "<" || token.text == "(" || token.text == "[") ++nesting;
        else if (token.text == ">" || token.text == ")" || token.text == "]") --nesting;
        if (nesting < 0) throw Failure("Unbalanced template argument", source);
    }
    if (nesting != 0) throw Failure("Unbalanced template argument", source);
    return key.substr(0, at + 1) + prefix +
           specialize(
               name, arguments,
               {source.file, referenceBegin + prefix.size(), referenceBegin + prefix.size() + name.size()});
}
size_t Parser::skipDirective(size_t at) const {
    if (at + 1 >= tokens.size() || tokens[at + 1].text != "(")
        throw Failure("Expected '(' after " + tokens[at].text, tokens[at].span);
    int nesting = 0;
    for (auto i = at + 1; i < tokens.size() && !tokens[i].text.empty(); ++i) {
        if (tokens[i].text == "(")
            ++nesting;
        else if (tokens[i].text == ")" && --nesting == 0)
            return i + 1;
    }
    throw Failure("Unterminated " + tokens[at].text, tokens[at].span);
}
Json Parser::condition(const std::string& directive) {
    auto begin = expect(directive);
    requireVersion(9, directive, begin.span);
    expect("(");
    const auto first = peek().span.begin;
    requirementActive = directive == "!requires";
    assertionActive = directive == "!compiler_assert";
    Json pieces;
    try {
        pieces = expression();
    } catch (...) {
        requirementActive = assertionActive = false;
        throw;
    }
    requirementActive = assertionActive = false;
    const auto last = tokens[position - 1].span.end;
    std::string message;
    if (accept(","))
        message = string();
    begin.span.end = expect(")").span.end;
    return {{"condition", pieces},
            {"message", message},
            {"text", first <= last && last <= sourceText.size() ? sourceText.substr(first, last - first) : ""},
            {"source", spanJson(begin.span)}};
}
Json Parser::conditionAt(size_t at) {
    const auto saved = position;
    position = at;
    auto result = condition(tokens[at].text);
    position = saved;
    return result;
}
std::string Parser::importedInstantiation(const std::string& key, size_t at, const std::string& qualified,
                                          const TemplateSignature& signature, const std::string& argumentsText,
                                          size_t argumentsBegin, const SourceSpan& source) {
    std::vector<std::pair<std::string, SourceSpan>> arguments;
    size_t begin = 0;
    for (size_t i = 0; i <= argumentsText.size(); ++i) {
        if (i < argumentsText.size() && argumentsText[i] != ',')
            continue;
        auto first = argumentsText.find_first_not_of(" \t\r\n", begin);
        auto last = argumentsText.find_last_not_of(" \t\r\n", i == 0 ? 0 : i - 1);
        if (first == std::string::npos || first >= i)
            throw Failure("Template argument count mismatch for " + qualified, source);
        arguments.push_back({argumentsText.substr(first, last - first + 1),
                             {source.file, argumentsBegin + first, argumentsBegin + last + 1}});
        begin = i + 1;
    }
    if (arguments.size() != signature.parameters.size())
        throw Failure("Template argument count mismatch for " + qualified, source);
    const auto sameSource = [](const SourceSpan& a, const SourceSpan& b) {
        return a.file == b.file && a.begin == b.begin && a.end == b.end;
    };
    for (size_t i = 0; i < arguments.size(); ++i) {
        const auto& parameter = signature.parameters[i];
        const auto& [text, span] = arguments[i];
        Json entry = {{"variable", instanceVariable(parameter.name)},
                      {"structure", parameter.structure},
                      {"structure_source", spanJson(parameter.structureSource)},
                      {"source", spanJson(span)}};
        if (const auto forwarded = templateArguments.find(text); forwarded != templateArguments.end()) {
            if (forwarded->second.kind != "Instance")
                throw Failure("Template argument requires Instance, received " + forwarded->second.kind, span);
            const auto structure = forwarded->second.value.at("structure").get<std::string>();
            if (!sameSource(module.structures.at(structure).source, parameter.structureSource))
                throw Failure("Instance argument requires Instance<" + parameter.structure +
                                  ">, received Instance<" + structure + ">",
                              span);
            c.result.references.push_back({span, parameterSources.at(text)});
            entry["forward"] = forwarded->second.value.at("variable");
        } else if (validIdentifier(text))
            entry["instance"] = text;
        else
            throw Failure("Instance template argument requires the name of an ancestor's !use instance", span);
        pendingInstanceArguments.push_back(std::move(entry));
    }
    c.result.references.push_back({source, signature.source});
    return key.substr(0, at + 1) + signature.nameSpace + "." + signature.name;
}
std::string Parser::specialize(const std::string& name, const std::vector<TemplateArgument>& arguments,
                               const SourceSpan& source) {
    auto found = templates.find(name);
    if (found == templates.end())
        throw Failure("Unknown template control: " + name, source);
    const auto& declaration = found->second;
    if (arguments.size() != declaration.parameters.size())
        throw Failure("Template argument count mismatch for " + name, source);
    std::string signature = name;
    for (size_t i = 0; i < arguments.size(); ++i) {
        const auto& argument = arguments[i];
        if (argument.kind == "Instance") {
            // One generic body serves every instance; the site passes the control name.
            const auto& parameter = declaration.parameters[i];
            if (!argument.value.contains("source"))
                continue;
            Json entry = {{"variable", instanceVariable(parameter.text)},
                          {"structure", parameter.structure},
                          {"structure_source", spanJson(module.structures.at(parameter.structure).source)},
                          {"source", argument.value.at("source")}};
            if (argument.value.contains("forward"))
                entry["forward"] = argument.value.at("forward");
            else if (argument.value.contains("instance"))
                entry["instance"] = argument.value.at("instance");
            else
                continue;
            pendingInstanceArguments.push_back(std::move(entry));
            continue;
        }
        signature += ":" + Json::array({argument.kind, argument.value}).dump();
    }
    if (specializing.contains(signature) || specializing.size() >= 100)
        throw Failure("Recursive template specialization: " + name, source);
    c.result.references.push_back({source, declaration.source});
    if (specializations.contains(signature))
        return specializations.at(signature);
    if (specializations.size() >= 10000)
        throw Failure("Template specialization limit exceeded", source);
    const auto generatedName = instanceOnly(declaration.parameters)
                                   ? name
                                   : name + "__jx_template_" + std::to_string(specializations.size());
    specializations[signature] = generatedName;
    auto sitePending = std::move(pendingInstanceArguments);
    pendingInstanceArguments = Json::array();
    specializing.insert(signature);
    const auto savedPosition = position;
    auto savedIterationEnums = std::move(iterationEnums);
    iterationEnums.clear();
    const auto savedKey = iterationKey;
    const auto savedDepth = loopDepth;
    iterationKey = 0;
    loopDepth = 0;
    auto savedIterations = std::move(iterations);
    iterations.clear();
    auto savedConstants = std::move(constants);
    auto savedParameters = std::move(parameterSources);
    auto savedArguments = std::move(templateArguments);
    templateArguments.clear();
    constants = declaration.constants;
    parameterSources.clear();
    for (size_t i = 0; i < arguments.size(); ++i) {
        const auto& parameter = declaration.parameters[i];
        constants.erase(parameter.text);
        templateArguments[parameter.text] = arguments[i];
        if (parameter.kind == "Instance")
            templateArguments[parameter.text].value = {{"variable", instanceVariable(parameter.text)},
                                                       {"structure", parameter.structure}};
        if (arguments[i].value.is_number_integer())
            constants[parameter.text] = arguments[i].value.get<int64_t>();
        parameterSources[declaration.parameters[i].text] = declaration.parameters[i].span;
    }
    const auto inheritedKey = specializeKey(declaration.key, declaration.keySource);
    const auto at = inheritedKey.find('@');
    const auto outputKey = generatedName + (at == std::string::npos ? "" : inheritedKey.substr(at));
    // Instance-only templates are public definitions: never inline or factor them away.
    if (!instanceOnly(declaration.parameters))
        module.templateSpecializations[outputKey] = name;
    for (size_t i = 0; i < declaration.parameters.size(); ++i)
        if (declaration.parameters[i].kind == "Instance")
            module.instanceParameters[generatedName].push_back(
                module.structures.at(declaration.parameters[i].structure).source);
    for (const auto at : declaration.requirements)
        module.requirements[generatedName].push_back(conditionAt(at));
    if (!pendingInstanceArguments.empty())
        module.instanceArguments["/" + pointerKey(outputKey)] = std::move(pendingInstanceArguments);
    pendingInstanceArguments = Json::array();
    position = declaration.body;
    generatedTemplates[outputKey] = value("/" + pointerKey(outputKey), 1);
    pendingInstanceArguments = std::move(sitePending);
    position = savedPosition;
    iterationEnums = std::move(savedIterationEnums);
    iterationKey = savedKey;
    loopDepth = savedDepth;
    iterations = std::move(savedIterations);
    constants = std::move(savedConstants);
    parameterSources = std::move(savedParameters);
    templateArguments = std::move(savedArguments);
    specializing.erase(signature);
    return generatedName;
}
std::string Parser::alias(bool ranged, int64_t index) {
    const auto begin = expect("!alias");
    expect("(");
    std::string name;
    if (ranged) {
        expect("(");
        const auto parameter = identifier();
        expect(")");
        expect("-");
        expect(">");
        const auto old = constants.find(parameter.text);
        const bool shadowed = old != constants.end();
        const auto previous = shadowed ? old->second : 0;
        const auto savedParameters = parameterSources;
        parameterSources[parameter.text] = parameter.span;
        c.result.symbols.push_back(
            {parameter.text, "alias parameter", "integer range index", parameter.span});
        constants[parameter.text] = index;
        name = string();
        parameterSources = savedParameters;
        if (shadowed)
            constants[parameter.text] = previous;
        else
            constants.erase(parameter.text);
    } else
        name = string();
    expect(")");
    if (!validIdentifier(name))
        throw Failure("Alias must be an identifier after interpolation", begin.span);
    return name;
}
Json Parser::rangedUse(const std::string& path, size_t firstIndex) {
    const auto begin = expect("!use");
    expect("in");
    const auto [start, step, count] = parseRange();
    const auto type = useType();
    if (!module.structures.contains(type.text))
        throw Failure("Unknown structure: " + type.text, type.span);
    expect("as");
    const auto name = identifier();
    expect("[");
    expect("]");
    arrayDeclarations[name.text].push_back(name.span);
    auto& array = module.instanceArrays[name.text];
    if (!array.type.empty() && array.type != type.text)
        throw Failure("An instance array must use the same structure type", name.span);
    array.type = type.text;
    array.source = name.span;
    c.result.symbols.push_back({name.text, "instance array", type.text, name.span});
    Json allocation;
    if (accept("at")) {
        expect("(");
        allocation = allocationExpression();
        expect(")");
    }
    const auto aliasStart = position;
    const bool hasAlias = peek().text == "!alias";
    if (hasAlias)
        alias(true, start); // Validate even an empty range.
    const auto aliasEnd = position;
    const auto source = SourceSpan{begin.span.file, begin.span.begin, tokens.at(position - 1).span.end};
    Json items = Json::array();
    for (int64_t n = 0; n < count; ++n) {
        const auto i = start + n * step;
        if (++expandedValues > 100000)
            throw Failure("Expansion exceeds 100000 values", source);
        const auto index = std::to_string(firstIndex + items.size());
        const auto itemPath = path + "/" + index;
        const auto instance = name.text + "_" + std::to_string(i);
        array.members.emplace_back(i, instance);
        Json item = {{"__jx", "use"}, {"type", type.text}, {"name", instance}, {"source", spanJson(source)}};
        if (hasAlias) {
            position = aliasStart;
            item["alias"] = alias(true, i);
            position = aliasEnd;
        }
        if (!allocation.is_null()) {
            if (!module.structures.contains(type.text))
                throw Failure("Unknown structure: " + type.text, type.span);
            item["start"] = {
                {"operation", "+"},
                {"left", allocation},
                {"right", static_cast<uint64_t>(items.size()) * module.structures.at(type.text).slots},
                {"source", spanJson(source)}};
        }
        module.directives.insert(itemPath);
        c.result.mappings.push_back({itemPath, source, instance, {}});
        items.push_back(std::move(item));
    }
    return items;
}
Json Parser::localReference() {
    auto begin = take();
    const auto contextSource = begin.span;
    const auto context = begin.text;
    std::string control;
    if (context != "this" && accept("(")) {
        control = string();
        expect(")");
    }
    expect(".");
    auto space = identifier();
    if (space.text != "property" && space.text != "variable")
        throw Failure("Native contexts support property and variable", space.span);
    if (context != "this" && space.text != "property")
        throw Failure("Ancestor and sibling contexts support only runtime properties", space.span);
    expect(".");
    auto nameSource = peek().span;
    auto name = peek().text.starts_with('"') ? string() : identifier().text;
    const char prefix = space.text == "property" ? '#' : '$';
    if (!name.empty() && name.front() == prefix)
        name.erase(0, 1);
    if (!validIdentifier(name))
        throw Failure("Local reference name must be an identifier with its optional matching prefix",
                      nameSource);
    begin.span.end = tokens.at(position - 1).span.end;
    Json result = {{"__jx", "ref"},
                   {"local", space.text},
                   {"context", context},
                   {"member", name},
                   {"context_source", spanJson(contextSource)},
                   {"member_source", spanJson(nameSource)},
                   {"source", spanJson(begin.span)}};
    if (!control.empty())
        result["control"] = control;
    return result;
}
Json Parser::reference() {
    auto begin = expect("!ref");
    expect("(");
    if (peek().text == "this" || peek().text == "ancestor" || peek().text == "sibling") {
        auto local = localReference();
        begin.span.end = expect(")").span.end;
        local["source"] = spanJson(begin.span);
        return local;
    }
    auto instance = instanceName();
    Json index;
    Json range;
    const auto parameter = templateArguments.find(instance.text);
    const bool instanceParameter = parameter != templateArguments.end() && parameter->second.kind == "Instance";
    if (instanceParameter && peek().text == "[")
        fail("Instance parameters name one instance; they cannot be indexed");
    if (accept("[")) {
        arrayReferences.emplace_back(instance.text, instance.span);
        if (++indexDepth > 128)
            fail("Maximum reference index depth exceeded");
        const auto source = peek().span;
        if (accept("!expandrange")) {
            expect("(");
            index = expression();
            expect(",");
            const auto minimum = integer();
            expect(",");
            const auto maximum = integer();
            expect(")");
            if (minimum < 0 || maximum < minimum || maximum > 1000000)
                throw Failure("!expandrange requires 0 <= minimum <= maximum <= 1000000 (maximum exclusive)",
                              source);
            range = Json::array({minimum, maximum});
        } else
            index = expression();
        index = IntegerExpression(index, source).lower(true, true);
        if (!index.is_number_integer())
            requireVersion(3, "Runtime array selection", source);
        --indexDepth;
        expect("]");
        if (index.is_number_integer() && range.is_null()) {
            instance.text += "_" + std::to_string(index.get<int64_t>());
            index = nullptr;
        } else if (index.is_number_integer())
            index = Json::array({std::to_string(index.get<int64_t>())});
    }
    expect(".");
    auto member = memberName();
    bool present = false;
    Json rowIndex;
    bool cast = false;
    while (peek().text == "." || peek().text == "[") {
        if (accept("[")) {
            requireVersion(6, "Structure array references", tokens[position - 1].span);
            const auto source = peek().span;
            auto parts = expression();
            const auto index = IntegerExpression(parts, source).lower(true, true);
            if (!index.is_number_integer() && module.languageVersion >= 10) {
                // A runtime row of a ResizableArray, such as a factory row's #collection_index.
                if (!rowIndex.is_null())
                    throw Failure("A reference takes one runtime row index", source);
                rowIndex = index;
                member.text += "[#]";
                member.span.end = expect("]").span.end;
                continue;
            }
            if (!index.is_number_integer() || index.get<int64_t>() < 0)
                throw Failure("Structure array indices must be nonnegative compile-time integers", source);
            member.text += "[" + std::to_string(index.get<int64_t>()) + "]";
            member.span.end = expect("]").span.end;
        } else {
            expect(".");
            if (accept("!cast")) {
                requireVersion(10, "!cast", tokens[position - 1].span);
                if (cast)
                    fail("A reference takes one variant cast");
                expect("(");
                auto type = memberName();
                if (templateArguments.contains(type.text) && templateArguments.at(type.text).kind == "Type")
                    type.text = templateArguments.at(type.text).value.get<std::string>();
                if (!module.structures.contains(type.text))
                    throw Failure("Unknown variant structure '" + type.text + "'", type.span);
                c.result.references.push_back({type.span, module.structures.at(type.text).source});
                member.text += ".!" + type.text;
                member.span.end = expect(")").span.end;
                cast = true;
                if (peek().text != ".")
                    fail("Select a field after !cast");
                continue;
            }
            const auto segment = memberName();
            if (segment.text == "present" && peek().text == ")") {
                present = true;
                break;
            }
            requireVersion(5, "Nested field references", segment.span);
            member.text += "." + segment.text;
            member.span.end = segment.span.end;
        }
    }
    auto end = expect(")");
    begin.span.end = end.span.end;
    Json result = {{"__jx", "ref"},         {"instance", instance.text},
                   {"member", member.text}, {"member_source", spanJson(member.span)},
                   {"present", present},    {"source", spanJson(begin.span)}};
    if (!index.is_null())
        result["index"] = std::move(index);
    if (!range.is_null())
        result["range"] = std::move(range);
    if (!rowIndex.is_null())
        result["row_index"] = std::move(rowIndex);
    if (instanceParameter) {
        c.result.references.push_back({instance.span, parameterSources.at(instance.text)});
        result["parameter"] = parameter->second.value.at("variable");
        result["structure"] = parameter->second.value.at("structure");
    }
    return result;
}
Json Parser::packetInfo() {
    auto begin = take();
    requireVersion(10, begin.text, begin.span);
    expect("(");
    Json result;
    if (begin.text == "!heap_size") {
        const auto instance = instanceName();
        result = {{"__jx", "ref"},
                  {"instance", instance.text},
                  {"member", ""},
                  {"member_source", spanJson(instance.span)},
                  {"present", false}};
        const auto parameter = templateArguments.find(instance.text);
        if (parameter != templateArguments.end() && parameter->second.kind == "Instance") {
            c.result.references.push_back({instance.span, parameterSources.at(instance.text)});
            result["parameter"] = parameter->second.value.at("variable");
            result["structure"] = parameter->second.value.at("structure");
        }
    } else {
        if (peek().text != "!ref")
            throw Failure(begin.text + " takes a packet field: " + begin.text + "(!ref(packet.Frame.Field))",
                          peek().span);
        result = reference();
        if (result.contains("local") || result.contains("index"))
            throw Failure(begin.text + " takes a packet field with compile-time indices", begin.span);
    }
    begin.span.end = expect(")").span.end;
    result["info"] = begin.text.substr(1);
    result["source"] = spanJson(begin.span);
    return result;
}
Json Parser::slotMetadata() {
    auto begin = take();
    expect("(");
    auto field = reference();
    auto end = expect(")");
    begin.span.end = end.span.end;
    if (field.contains("local"))
        throw Failure(begin.text + " requires a structure field; local values have no collection slot",
                      begin.span);
    if (field.contains("index"))
        throw Failure(begin.text + " requires a compile-time array index", begin.span);
    if (field.value("present", false))
        throw Failure(begin.text + " requires a field reference without .present", begin.span);
    return {{"__jx", begin.text.substr(1)}, {"reference", field}, {"source", spanJson(begin.span)}};
}

Json Parser::expression(int minimum, size_t depth) {
    if (depth > 128)
        fail("Maximum expression depth exceeded");
    Json parts = Json::array();
    if (accept("(")) {
        parts.push_back("(");
        for (auto& part : expression(0, depth + 1))
            parts.push_back(part);
        expect(")");
        parts.push_back(")");
    } else if (peek().text == "-" || peek().text == "not") {
        auto op = take().text;
        if (op == "-" && !peek().text.empty() &&
            std::isdigit(static_cast<unsigned char>(peek().text.front()))) {
            parts.push_back("-" + take().text);
        } else {
            parts.push_back("(");
            if (op == "-")
                parts.push_back("0");
            parts.push_back(op);
            for (auto& part : expression(6, depth + 1))
                parts.push_back(part);
            parts.push_back(")");
        }
    } else if (peek().text == "!ancestor_uses") {
        auto begin = take();
        if (!requirementActive)
            throw Failure("!ancestor_uses is only valid in !requires", begin.span);
        expect("<");
        auto type = typeIdentifier();
        auto resolved = type.text;
        if (templateArguments.contains(resolved) && templateArguments.at(resolved).kind == "Type")
            resolved = templateArguments.at(resolved).value.get<std::string>();
        if (!module.structures.contains(resolved))
            throw Failure("!ancestor_uses requires a structure type", type.span);
        c.result.references.push_back({type.span, module.structures.at(resolved).source});
        begin.span.end = expect(">").span.end;
        parts.push_back({{"__jx", "ancestor_uses"},
                         {"structure", resolved},
                         {"structure_source", spanJson(module.structures.at(resolved).source)},
                         {"source", spanJson(begin.span)}});
    } else if (peek().text == "!validate") {
        auto begin = take();
        if (!assertionActive)
            throw Failure("!validate is only valid in !compiler_assert", begin.span);
        expect("(");
        const auto type = typeIdentifier();
        if (!module.structures.contains(type.text) || module.structures.at(type.text).transport != "Binding")
            throw Failure("!validate takes a Binding transport structure", type.span);
        c.result.references.push_back({type.span, module.structures.at(type.text).source});
        begin.span.end = expect(")").span.end;
        parts.push_back({{"__jx", "validate"}, {"structure", type.text}, {"source", spanJson(begin.span)}});
    } else if (peek().text == "!indexof" || peek().text == "!collectionof")
        parts.push_back(slotMetadata());
    else if (peek().text == "!ref")
        parts.push_back(reference());
    else if (runtimeLookup())
        parts.push_back(lookup());
    else if (staticLength())
        parts.push_back(std::to_string(length()));
    else if (mathToken(peek().text) || peek().text == "!reflect" || staticVariable(peek().text)) {
        auto data = staticValue();
        if (!data.is_primitive())
            fail("Expected a scalar static expression");
        parts.push_back(data.dump());
    } else if (packetInfoToken(peek().text))
        parts.push_back(packetInfo());
    else if (indexDepth && (peek().text == "this" || peek().text == "ancestor" || peek().text == "sibling"))
        parts.push_back(localReference());
    else if (peek().text == "!sizeof" || peek().text == "!offsetof")
        parts.push_back({{"__jx", "static"}, {"value", allocationExpression(3)}});
    else if (transformActive && peek().text == "this")
        parts.push_back(transformSelf());
    else if (transformParameter && peek().text == transformParameter->text) {
        const auto parameter = take();
        parts.push_back({{"__jx", "transform_parameter"}});
        c.result.references.push_back({parameter.span, transformParameter->span});
    } else if (module.languageVersion >= 11 && peek().text.starts_with('"') &&
               peek().text.find("${") != std::string::npos) {
        parts.push_back(Json(string()).dump());
    } else {
        auto token = constantToken();
        if (templateArguments.contains(token.text) && !constants.contains(token.text)) {
            const auto& argument = templateArguments.at(token.text);
            if (argument.kind == "Type" || argument.kind == "Control")
                throw Failure("Expected a value parameter in expression", token.span);
            c.result.references.push_back({token.span, parameterSources.at(token.text)});
            token.text = argument.value.dump();
        } else if (constants.contains(token.text)) {
            if (parameterSources.contains(token.text))
                c.result.references.push_back({token.span, parameterSources.at(token.text)});
            else if (module.constants.contains(token.text))
                c.result.references.push_back({token.span, module.constants.at(token.text).source});
            token.text = std::to_string(constants.at(token.text));
        }
        auto literal = Json::parse(token.text, nullptr, false);
        if (!literal.is_number() && !literal.is_boolean() && !literal.is_string())
            throw Failure("Expected literal, !ref or parenthesized expression", token.span);
        parts.push_back(token.text);
    }
    static const std::map<std::string, int> precedence{{"or", 1}, {"and", 2}, {"=", 3}, {"<", 3}, {">", 3},
                                                       {"+", 4},  {"-", 4},   {"*", 5}, {"/", 5}};
    while (precedence.contains(peek().text) && precedence.at(peek().text) >= minimum) {
        auto op = take().text;
        parts.push_back(op);
        for (auto& part : expression(precedence.at(op) + 1, depth + 1))
            parts.push_back(part);
    }
    return parts;
}
Json Parser::allocationExpression(int minimum, size_t depth) {
    if (depth > 128)
        fail("Maximum allocation expression depth exceeded");
    const auto source = peek().span;
    Json value;
    if (accept("(")) {
        value = allocationExpression(0, depth + 1);
        expect(")");
    } else if (accept("!sizeof")) {
        expect("<");
        const auto type = peek();
        auto resolved = type.text;
        if (templateArguments.contains(resolved) && templateArguments.at(resolved).kind == "Type")
            resolved = templateArguments.at(resolved).value.get<std::string>();
        if (module.structures.contains(resolved)) {
            take();
            const auto& structure = module.structures.at(resolved);
            value = structure.slots;
            c.result.references.push_back({type.span, parameterSources.contains(type.text) ?
                parameterSources.at(type.text) : structure.source});
        } else {
            requireVersion(8, "Storage type sizeof", type.span);
            Structure storage;
            storage.fields = fieldType("value", type.span, storage);
            pack(storage);
            value = storage.slots;
        }
        expect(">");
    } else if (accept("!offsetof")) {
        expect("<");
        auto name = instanceName();
        expect(">");
        value = {{"operation", "offset"}, {"instance", name.text}, {"source", spanJson(name.span)}};
    } else
        value = integer();
    static const std::map<std::string, int> precedence{{"+", 1}, {"-", 1}, {"*", 2}, {"/", 2}};
    while (precedence.contains(peek().text) && precedence.at(peek().text) >= minimum) {
        auto op = take().text;
        value = {{"operation", op},
                 {"left", value},
                 {"right", allocationExpression(precedence.at(op) + 1, depth + 1)},
                 {"source", spanJson(source)}};
    }
    return value;
}
Json Parser::value(const std::string& path, size_t depth) {
    if (!c.incremental || loopDepth || depth != 1 || peek().text != "{" || !templateArguments.empty())
        return valueUncached(path, depth);
    const auto begin = peek().span;
    size_t endPosition = position;
    int balance = 0;
    bool eligible = true;
    do {
        const auto& token = tokens.at(endPosition++);
        if (token.text.empty()) return valueUncached(path, depth);
        if (token.text == "{" || token.text == "[") ++balance;
        if (token.text == "}" || token.text == "]") --balance;
        if (token.text == "!rand" || token.text == "!for" || token.text == "!template" || token.text == "!insert_control" ||
            (token.text == "!use" && tokens.at(endPosition).text == "in") ||
            (token.text.starts_with('"') && (token.text.find('<') != std::string::npos ||
                                             token.text.find("${") != std::string::npos))) eligible = false;
    } while (balance > 0);
    if (!eligible) return valueUncached(path, depth);
    const auto end = tokens.at(endPosition - 1).span.end;
    if (!environmentReady) {
        Json environment = {{"header", sourceText.substr(0, documentStart)}, {"constants", constants},
                            {"imports", Json::object()}, {"templates", Json::array()}};
        // Only semantic dependencies of this module affect its pieces. Importing
        // parents and unrelated modules must not invalidate an unchanged child.
        std::set<std::string> visited;
        std::function<void(const std::string&)> dependencies = [&](const std::string& importer) {
            for (const auto& edge : c.importEdges) {
                if (edge.at("importer") != importer) continue;
                const auto file = edge.at("resolved").get<std::string>();
                if (!visited.insert(file).second) continue;
                environment["imports"][file] = c.sources.at(file);
                dependencies(file);
            }
        };
        dependencies(begin.file);
        // Eligible pieces cannot instantiate a template. Names still matter:
        // using a template without explicit arguments must remain an error.
        for (const auto& [name, definition] : templates) environment["templates"].push_back(name);
        c.parsedEnvironments[begin.file] = std::move(environment);
        environmentReady = true;
    }
    auto& pieces = c.parsedPieces[begin.file];
    if (pieces.is_null()) pieces = Json::object();
    const auto& previous = c.previousPieces;
    if (c.previousEnvironments.contains(begin.file) &&
        c.previousEnvironments[begin.file] == c.parsedEnvironments[begin.file] &&
        previous.contains(begin.file) && previous[begin.file].contains(path) &&
        c.previousSources.contains(begin.file)) {
        auto cached = previous[begin.file][path];
        const auto oldBegin = cached.at("begin").get<size_t>();
        const auto oldEnd = cached.at("end").get<size_t>();
        const auto& oldSource = c.previousSources.at(begin.file);
        if (oldBegin <= oldEnd && oldEnd <= oldSource.size() &&
            cached.at("namespace") == currentNamespace && oldEnd - oldBegin == end - begin.begin &&
            oldSource.compare(oldBegin, oldEnd - oldBegin, sourceText, begin.begin, end - begin.begin) == 0) {
            const auto relocate = [&](SourceSpan& span) {
                if (span.file == begin.file && span.begin >= oldBegin && span.end <= oldEnd) {
                    span.begin = begin.begin + (span.begin - oldBegin);
                    span.end = begin.begin + (span.end - oldBegin);
                }
            };
            auto mappings = cached.at("mappings").get<std::vector<SourceMapping>>();
            auto references = cached.at("references").get<std::vector<Reference>>();
            auto symbols = cached.at("symbols").get<std::vector<Symbol>>();
            auto hints = cached.at("hints").get<std::vector<Diagnostic>>();
            auto declarations = cached.at("declarations").get<std::map<std::string, SourceSpan>>();
            auto directives = cached.at("directives").get<std::set<std::string>>();
            auto arrays = cached.at("arrays").get<std::vector<std::pair<std::string, SourceSpan>>>();
            auto parsed = cached.at("parsed");
            for (auto& item : mappings) relocate(item.source);
            for (auto& item : references) { relocate(item.source); relocate(item.definition); }
            for (auto& item : symbols) relocate(item.source);
            for (auto& item : hints) relocate(item.source);
            for (auto& [key, span] : declarations) relocate(span);
            for (auto& [name, span] : arrays) relocate(span);
            for (const auto& pointer : cached.at("spans")) {
                auto& encoded = parsed.at(Json::json_pointer(pointer.get<std::string>()));
                auto span = encoded.get<SourceSpan>();
                relocate(span); encoded = span;
            }
            const auto count = cached.at("values").get<size_t>();
            if (count > 100000 - expandedValues) fail("Expansion exceeds 100000 values");
            expandedValues += count;
            c.result.mappings.insert(c.result.mappings.end(), mappings.begin(), mappings.end());
            c.result.references.insert(c.result.references.end(), references.begin(), references.end());
            c.result.symbols.insert(c.result.symbols.end(), symbols.begin(), symbols.end());
            c.result.hints.insert(c.result.hints.end(), hints.begin(), hints.end());
            module.declarations.insert(declarations.begin(), declarations.end());
            module.directives.insert(directives.begin(), directives.end());
            arrayReferences.insert(arrayReferences.end(), arrays.begin(), arrays.end());
            cached["begin"] = begin.begin; cached["end"] = end;
            cached["parsed"] = parsed; cached["mappings"] = mappings; cached["references"] = references;
            cached["symbols"] = symbols; cached["hints"] = hints; cached["declarations"] = declarations;
            cached["arrays"] = arrays;
            pieces[path] = std::move(cached);
            position = endPosition;
            ++c.reusedPieces;
            return parsed;
        }
    }
    const auto nm = c.result.mappings.size(), nr = c.result.references.size(), ns = c.result.symbols.size();
    const auto nh = c.result.hints.size(), na = arrayReferences.size(), nv = expandedValues;
    auto parsed = valueUncached(path, depth);
    Json declarations = Json::object(), directives = Json::array(), spans = Json::array();
    for (const auto& [key, span] : module.declarations)
        if (key.starts_with(path + "/")) declarations[key] = span;
    // Only compiler-authored directive payloads carry embedded source locations.
    std::set<std::string> embedded;
    std::function<void(const Json&, const std::string&)> collect = [&](const Json& value, const std::string& pointer) {
        if (value.is_object() && value.size() == 3 && value.contains("file") && value.contains("begin") && value.contains("end")) {
            embedded.insert(pointer); return;
        }
        if (value.is_object()) for (const auto& [key, child] : value.items()) collect(child, pointer + "/" + pointerKey(key));
        if (value.is_array()) for (size_t i = 0; i < value.size(); ++i) collect(value[i], pointer + "/" + std::to_string(i));
    };
    for (const auto& key : module.directives) if (key == path || key.starts_with(path + "/")) {
        directives.push_back(key);
        const auto relative = key.substr(path.size());
        collect(parsed.at(Json::json_pointer(relative)), relative);
    }
    for (const auto& pointer : embedded) spans.push_back(pointer);
    pieces[path] = {{"begin", begin.begin}, {"end", end}, {"namespace", currentNamespace}, {"parsed", parsed},
        {"declarations", declarations}, {"directives", directives}, {"spans", spans},
        {"mappings", std::vector<SourceMapping>(c.result.mappings.begin() + nm, c.result.mappings.end())},
        {"references", std::vector<Reference>(c.result.references.begin() + nr, c.result.references.end())},
        {"symbols", std::vector<Symbol>(c.result.symbols.begin() + ns, c.result.symbols.end())},
        {"hints", std::vector<Diagnostic>(c.result.hints.begin() + nh, c.result.hints.end())},
        {"arrays", std::vector<std::pair<std::string, SourceSpan>>(arrayReferences.begin() + na, arrayReferences.end())},
        {"values", expandedValues - nv}};
    ++c.rebuiltPieces;
    return parsed;
}

void Parser::objectMembers(Json& result, const std::string& path, size_t depth) {
    std::vector<std::string> locals;
    while (!accept("}")) {
        if (accept("!for")) {
            forLoop(result, path, depth);
            if (accept("}"))
                break;
            expect(",");
            continue;
        }
        if (loopDepth && accept("!const")) {
            const auto name = identifier();
            requireVersion(11, "Loop constants", name.span);
            if (builtinType(name.text) || declared(name.text) || staticVariable(name.text) ||
                templateArguments.contains(name.text))
                throw Failure("Duplicate loop constant '" + name.text + "'", name.span);
            expect("=");
            auto data = staticExpression();
            expect(";");
            if (data.is_number_integer())
                constants[name.text] = staticInteger(data, name.span);
            else
                iterations[name.text] = std::move(data);
            locals.push_back(name.text);
            continue;
        }
        if (peek().text == "!select_group") {
            if (!path.empty() || loopDepth)
                fail("Selection groups belong at the document root");
            position = templateEnds.at(position);
            accept(",");
            continue;
        }
        if (peek().text == "!compiler_assert") {
            if (!path.empty() || loopDepth)
                fail("!compiler_assert belongs at the document root or among declarations");
            module.assertions.push_back(condition("!compiler_assert"));
            if (accept("}"))
                break;
            expect(",");
            continue;
        }
        std::vector<size_t> requirements;
        while (peek().text == "!requires") {
            // Nested controls are instantiated where they stand; only root definitions are reusable.
            if (!path.empty() || loopDepth)
                fail("!requires belongs above a root control definition");
            requireVersion(9, "!requires", peek().span);
            requirements.push_back(position);
            position = skipDirective(position);
        }
        if (!requirements.empty() && !peek().text.starts_with('"') && peek().text != "!template")
            throw Failure("!requires must precede a control definition", tokens[requirements.back()].span);
        if (peek().text == "!template") {
            if (!path.empty() || loopDepth)
                fail("Control templates must be declared at the document root");
            position = templateEnds.at(position);
            if (accept("}"))
                break;
            expect(",");
            continue;
        }
        auto keySource = peek().span;
        pendingInstanceArguments = Json::array();
        auto key = specializeKey(string(), keySource);
        auto instanceArguments = std::move(pendingInstanceArguments);
        pendingInstanceArguments = Json::array();
        expect(":");
        if (result.contains(key))
            throw Failure("Duplicate object key '" + key + "'", keySource);
        module.declarations[path + "/" + pointerKey(key)] = keySource;
        result[key] = value(path + "/" + pointerKey(key), depth + 1);
        if (!instanceArguments.empty()) {
            if (!result[key].is_object())
                throw Failure("Instance arguments require a control body object", keySource);
            module.instanceArguments[path + "/" + pointerKey(key)] = std::move(instanceArguments);
        }
        if (!requirements.empty()) {
            if (key == "namespace" || !result[key].is_object())
                throw Failure("!requires must precede a control definition",
                              tokens[requirements.front()].span);
            for (const auto at : requirements)
                module.requirements[key.substr(0, key.find('@'))].push_back(conditionAt(at));
        }
        if (path.empty() && key == "namespace" && result[key].is_string())
            currentNamespace = result[key].get<std::string>();
        if (accept("}"))
            break;
        expect(",");
    }
    for (const auto& name : locals) {
        constants.erase(name);
        iterations.erase(name);
    }
}

Json Parser::valueUncached(const std::string& path, size_t depth) {
    if (depth > 128)
        fail("Maximum nesting depth exceeded");
    if (++expandedValues > 100000)
        fail("Expansion exceeds 100000 values");
    const auto begin = peek().span;
    if (peek().text == "!ref" || peek().text == "!indexof" || peek().text == "!collectionof" ||
        peek().text == "!expr" || peek().text == "!use" || peek().text == "!packgroup" ||
        (packetInfoToken(peek().text) && !staticLength()) || runtimeLookup())
        module.directives.insert(path);
    Json result;
    if (peek().text == "{" && path.empty())
        discoverTemplates();
    if (peek().text == "!insert_control")
        result = insertControl(path);
    else if (runtimeLookup())
        result = lookup();
    else if (staticLength())
        result = length();
    else if (mathToken(peek().text) || peek().text == "!reflect" || staticVariable(peek().text))
        result = staticValue();
    else if (accept("{")) {
        result = Json::object();
        objectMembers(result, path, depth);
    } else if (accept("[")) {
        result = Json::array();
        while (!accept("]")) {
            if (peek().text == "!use" && tokens.at(position + 1).text == "in") {
                auto items = rangedUse(path, result.size());
                for (auto& item : items)
                    result.push_back(std::move(item));
            } else if (accept("!for")) {
                forLoop(result, path, depth);
            } else
                result.push_back(value(path + "/" + std::to_string(result.size()), depth + 1));
            if (accept("]"))
                break;
            if (!accept(";"))
                expect(",");
        }
    } else if (peek().text == "!indexof" || peek().text == "!collectionof")
        result = slotMetadata();
    else if (peek().text == "!ref")
        result = reference();
    else if (packetInfoToken(peek().text))
        result = packetInfo();
    else if (peek().text == "!sizeof" || peek().text == "!offsetof") {
        module.directives.insert(path);
        result = {{"__jx", "static"}, {"value", allocationExpression(3)}};
    } else if (accept("!expr")) {
        expect("(");
        auto pieces = expression();
        expect(")");
        result = {{"__jx", "expr"}, {"pieces", pieces}, {"source", spanJson(begin)}};
    } else if (accept("!packgroup")) {
        auto name = instanceName();
        result = {{"__jx", "packgroup"}, {"name", name.text}, {"source", spanJson(name.span)}};
        if (accept("at")) {
            expect("(");
            result["start"] = allocationExpression();
            expect(")");
        }
        bool aggressive = false;
        while (peek().text == "!pack_aggressive" || peek().text == "!aggressive" || peek().text == "!alias") {
            const auto modifier = take();
            if (modifier.text == "!pack_aggressive" || modifier.text == "!aggressive") {
                if (aggressive)
                    throw Failure("Duplicate packing modifier", modifier.span);
                aggressive = true;
            } else if (modifier.text == "!alias") {
                if (result.contains("alias"))
                    throw Failure("Duplicate alias modifier", modifier.span);
                --position;
                result["alias"] = alias();
            }
        }
        result["aggressive"] = aggressive;
        result["members"] = value(path + "/members", depth + 1);
        if (!result["members"].is_array() || result["members"].empty())
            throw Failure("Pack group requires a nonempty array of !use instances", name.span);
    } else if (accept("!use")) {
        auto type = useType();
        auto name = accept("as") ? instanceName() : type;
        result = {{"__jx", "use"}, {"type", type.text}, {"name", name.text}, {"source", spanJson(name.span)}};
        if (accept("at")) {
            expect("(");
            result["start"] = allocationExpression();
            expect(")");
        }
        if (peek().text == "!alias")
            result["alias"] = alias();
    } else if (peek().text.starts_with('"'))
        result = string();
    else if (templateArguments.contains(peek().text)) {
        const auto token = take();
        const auto& argument = templateArguments.at(token.text);
        if (argument.kind == "Type")
            throw Failure("Type parameters cannot be used as JSON values", token.span);
        result = argument.value;
        c.result.references.push_back({token.span, parameterSources.at(token.text)});
    } else if (constants.contains(peek().text) || module.enumerations.contains(peek().text)) {
        auto token = constantToken();
        if (parameterSources.contains(token.text))
            c.result.references.push_back({token.span, parameterSources.at(token.text)});
        else if (module.constants.contains(token.text))
            c.result.references.push_back({token.span, module.constants.at(token.text).source});
        result = constants.at(token.text);
    } else {
        auto t = take();
        if (t.text == "-") {
            if (peek().text.empty() || !std::isdigit(static_cast<unsigned char>(peek().text.front())))
                fail("Expected number after '-'");
            t.text += take().text;
        }
        try {
            result = Json::parse(t.text);
        } catch (const std::exception&) {
            throw Failure("Expected JSON value or directive", t.span);
        }
    }
    auto span = begin;
    span.end = tokens.at(position - 1).span.end;
    c.result.mappings.push_back({path, span, {}, {}});
    return result;
}
void Parser::emitLayout() {
    LayoutEmission emission;
    const auto begin = expect("!emitlayout");
    expect("(");
    do {
        auto first = instanceName();
        LayoutSelection selection{first.text, first.span};
        while (accept("/")) {
            auto part = instanceName();
            selection.control += "/" + part.text;
            selection.source.end = part.span.end;
        }
        emission.selections.push_back(std::move(selection));
    } while (accept(","));
    expect(")");
    expect("to");
    emission.destination = string();
    if (emission.destination.empty())
        throw Failure("Layout destination must not be empty", begin.span);
    auto end = expect(";");
    emission.source = begin.span;
    emission.source.end = end.span.end;
    module.emissions.push_back(std::move(emission));
}
Module Parser::parse() {
    ProfileScope profile(c.options, "Read language header");
    languageHeader();
    profile.step("Expand definitions");
    expandDefinitions();
    // Lexical call order is independent of file paths, whitespace and cache hits.
    for (size_t i = 0; i < tokens.size(); ++i)
        if (tokens[i].text == "!rand")
            randomSites.emplace(i, randomSites.size());
    profile.step("Parse declarations and imports");
    while (peek().text.starts_with("!")) {
        if (peek().text == "!select_group")
            fail("Selection groups belong inside the document root");
        else if (peek().text == "!compiler")
            compilerOptions();
        else if (peek().text == "!compiler_assert") {
            module.assertions.push_back(condition("!compiler_assert"));
            accept(";");
        } else if (peek().text == "!emitlayout")
            emitLayout();
        else if (accept("!using"))
            usingAlias(false);
        else if (peek().text == "!import" && tokens.at(position + 1).text != "{")
            importData();
        else if (accept("!import")) {
            expect("{");
            std::vector<Token> names;
            do {
                names.push_back(identifier());
            } while (accept(","));
            expect("}");
            expect("from");
            auto pathToken = peek();
            auto path = string();
            expect(";");
            Module imported;
            try {
                if (!c.options.resolveImport)
                    throw Failure("Imports require a host resolver", pathToken.span);
                if (path.ends_with(".json"))
                    throw Failure("A .json file has no declarations; import it whole with "
                                  "!import Name as data from \"" + path + "\";", pathToken.span);
                ProfileScope importProfile(c.options, "Resolve and read import");
                auto source = c.options.resolveImport(pathToken.span.file, path);
                if (c.incremental) c.importEdges.push_back({{"importer", pathToken.span.file}, {"specifier", path}, {"resolved", source.id}});
                importProfile.step("Parse imported module");
                imported = c.load(source.id, source.text);
                requireVersion(imported.languageVersion, "Importing '" + path + "'", pathToken.span);
            } catch (const Failure&) {
                throw;
            } catch (const std::exception& e) {
                throw Failure(e.what(), pathToken.span);
            }
            for (auto& name : names) {
                if (auto entry = imported.templates.find(name.text); entry != imported.templates.end()) {
                    requireVersion(9, "Template imports", name.span);
                    const auto qualified = entry->second.nameSpace + "." + name.text;
                    if (importedTemplates.contains(name.text) || importedTemplates.contains(qualified))
                        throw Failure("Duplicate import", name.span);
                    importedTemplates[name.text] = entry->second;
                    importedTemplates[qualified] = entry->second;
                    if (!entry->second.requirements.empty())
                        module.requirements[qualified] = entry->second.requirements;
                    c.result.references.push_back({name.span, entry->second.source});
                    continue;
                }
                if (declared(name.text))
                    throw Failure("Duplicate import", name.span);
                if (auto entry = imported.builtinAliases.find(name.text);
                    entry != imported.builtinAliases.end() && entry->second.exported) {
                    module.builtinAliases[name.text] = entry->second;
                    module.builtinAliases[name.text].exported = false;
                    c.result.references.push_back({name.span, entry->second.source});
                    continue;
                }
                if (auto entry = imported.constants.find(name.text);
                    entry != imported.constants.end() && entry->second.exported) {
                    module.constants[name.text] = entry->second;
                    module.constants[name.text].exported = false;
                    if (entry->second.value.is_number_integer())
                        constants[name.text] = entry->second.value.get<int64_t>();
                    c.result.references.push_back({name.span, entry->second.source});
                    continue;
                }
                if (auto entry = imported.enumerations.find(name.text);
                    entry != imported.enumerations.end() && entry->second.exported) {
                    module.enumerations[name.text] = entry->second;
                    module.enumerations[name.text].exported = false;
                    for (const auto& [member, data] : entry->second.members)
                        constants[name.text + "." + member] = data.value;
                    c.result.references.push_back({name.span, entry->second.source});
                    continue;
                }
                auto found = imported.structures.find(name.text);
                if (found == imported.structures.end() || !found->second.exported)
                    throw Failure("Declaration is not exported: " + name.text, name.span);
                if (module.structures.contains(name.text))
                    throw Failure("Duplicate import", name.span);
                structureOrder.push_back(name.text);
                module.structures[name.text] = found->second;
                module.structures[name.text].exported = false;
                c.result.references.push_back({name.span, found->second.source});
            }
        } else {
            bool exported = accept("!export");
            if ((exported && accept("const")) || accept("!const"))
                constant(exported);
            else if (exported && accept("structure"))
                structure(true);
            else if (exported && accept("using"))
                usingAlias(true);
            else if ((exported && accept("enum")) || accept("!enum"))
                enumeration(exported);
            else {
                expect("!structure");
                structure(exported);
            }
        }
    }
    profile.step("Parse document and specialize templates");
    documentStart = peek().span.begin;
    if (!peek().text.empty())
        module.document = value("");
    profile.step("Finalize module");
    // Instance-only templates are native definitions even when only other files instantiate them.
    for (const auto& [name, declaration] : templates) {
        if (!instanceOnly(declaration.parameters))
            continue;
        std::vector<TemplateArgument> generic;
        generic.resize(declaration.parameters.size(), {"Instance", Json::object()});
        specialize(name, generic, declaration.source);
        TemplateSignature signature{name, currentNamespace, {}, declaration.source,
                                    module.requirements.contains(name) ? module.requirements.at(name)
                                                                       : Json::array()};
        for (const auto& parameter : declaration.parameters)
            signature.parameters.push_back(
                {parameter.text, parameter.structure, module.structures.at(parameter.structure).source});
        module.templates[name] = std::move(signature);
    }
    pendingInstanceArguments = Json::array();
    for (auto it = generatedTemplates.begin(); it != generatedTemplates.end(); ++it) {
        if (module.document.contains(it.key()))
            throw Failure("Generated template name collides with a control: " + it.key(), {});
        module.document[it.key()] = it.value();
    }
    while (peek().text == "!emitlayout" || peek().text == "!compiler_assert")
        if (peek().text == "!emitlayout")
            emitLayout();
        else {
            module.assertions.push_back(condition("!compiler_assert"));
            accept(";");
        }
    if (!peek().text.empty())
        fail("Unexpected content after document");
    if (!module.document.is_object())
        fail("UI document must be an object");
    checkRequirements(module);
    for (const auto& [name, source] : arrayReferences)
        if (arrayDeclarations.contains(name) && arrayDeclarations.at(name).size() == 1)
            c.result.references.push_back({source, arrayDeclarations.at(name).front()});
    return module;
}
} // namespace jsonuic::detail
