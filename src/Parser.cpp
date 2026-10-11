#include "Internal.hpp"
#include "Expression.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

namespace bedrock::jsonui::detail {
class Parser {
public:
    Parser(Context& context, const std::string& file, const std::string& text);
    Module parse();

private:
    Context& c;
    std::vector<Token> tokens;
    size_t position = 0;
    Module module;
    std::map<std::string, int64_t> constants;
    size_t expandedValues = 0;
    struct ControlTemplate {
        std::string key;
        std::vector<Token> parameters;
        std::map<std::string, int64_t> constants;
        size_t body = 0, end = 0;
        SourceSpan source;
        SourceSpan keySource;
    };
    std::map<std::string, ControlTemplate> templates;
    std::map<size_t, size_t> templateEnds;
    std::map<std::string, SourceSpan> parameterSources;
    std::map<std::string, std::string> specializations;
    std::set<std::string> specializing;
    Json generatedTemplates = Json::object();
    std::string currentNamespace;
    std::map<std::string, std::vector<SourceSpan>> arrayDeclarations;
    std::vector<std::pair<std::string, SourceSpan>> arrayReferences;
    size_t indexDepth = 0;
    void languageHeader();
    void requireVersion(int minimum, const std::string& feature, const SourceSpan& source) const;
    bool simpleInteger(size_t begin, size_t end) const;
    void controlTemplate();
    void discoverTemplates();
    std::string specializeKey(std::string key, const SourceSpan& source);
    std::string specialize(const std::string& name, const std::vector<int64_t>& arguments, const SourceSpan& source);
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
    Token instanceName(bool indexed = false);
    std::string string();
    int64_t integer();
    int64_t typeInteger();
    bool carrier();
    void structure(bool exported);
    void constant(bool exported);
    void compilerOptions();
    void emitLayout();
    Json value(const std::string& path, size_t depth = 0);
    Json reference();
    Json localReference();
    Json slotMetadata();
    Json rangedUse(const std::string& path, size_t firstIndex);
    std::string alias(bool ranged = false, int64_t index = 0);
    Json expression(int minimum = 0, size_t depth = 0);
    Json allocationExpression(int minimum = 0, size_t depth = 0);
};
Module Context::load(const std::string& file, const std::string& text) {
    if (loading.contains(file))
        throw Failure("Cyclic import", {file, 0, 0});
    if (modules.contains(file))
        return modules.at(file);
    loading.insert(file);
    result.dependencies.push_back(file);
    auto module = Parser(*this, file, text).parse();
    loading.erase(file);
    modules[file] = module;
    return module;
}
Parser::Parser(Context& context, const std::string& file, const std::string& text)
    : c(context), tokens(lex(file, text)) {}
void Parser::requireVersion(int minimum, const std::string& feature, const SourceSpan& source) const {
    if (module.languageVersion < minimum)
        throw Failure(feature + " requires !language " + std::to_string(minimum) +
            "; or newer (this file declares !language " + std::to_string(module.languageVersion) + ";)", source);
}
bool Parser::simpleInteger(size_t begin, size_t end) const {
    if (begin < end && tokens[begin].text == "-") ++begin;
    if (end != begin + 1) return false;
    const auto& text = tokens[begin].text;
    return !text.empty() && (std::isdigit(static_cast<unsigned char>(text.front())) ||
        std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_');
}
void Parser::languageHeader() {
    if (!accept("!language"))
        fail("Missing language version: start this file with !language N; or !language latest; (supported versions: 1.." +
            std::to_string(LanguageVersion) + ")");
    const auto version = take();
    // An explicit number or latest keeps the contract independent of declarations/imports.
    int number = LanguageVersion;
    if (version.text != "latest") {
        if (version.text.empty() || version.text.find_first_not_of("0123456789") != std::string::npos)
            throw Failure("!language requires an integer version literal in 1.." + std::to_string(LanguageVersion) + " or 'latest'", version.span);
        number = 0;
        for (char digit : version.text) {
            number = number * 10 + digit - '0';
            if (number > LanguageVersion) break;
        }
    }
    if (number < 1 || number > LanguageVersion)
        throw Failure("Unsupported language version '" + version.text + "'; supported versions: 1.." +
            std::to_string(LanguageVersion), version.span);
    expect(";");
    module.languageVersion = number;
    if (c.result.dependencies.size() == 1) c.result.languageVersion = number;

    // Inspect authored tokens too: unused templates must not hide newer syntax,
    // and each range hint appears once even when a template expands many times.
    for (size_t i = position; i + 1 < tokens.size(); ++i) {
        const auto& token = tokens[i];
        if (token.text == "!language")
            throw Failure("!language must appear exactly once, at the start of the file", token.span);
        if (token.text == "!compiler" || token.text == "!alias") requireVersion(2, token.text, token.span);
        if (token.text == "!expandrange" || token.text == "!compiledrange") {
            requireVersion(3, "!expandrange", token.span);
            const std::string migration = token.text == "!compiledrange" ? "Rename !compiledrange to !expandrange. " : "";
            c.result.hints.push_back({migration + "Runtime selection expands into generated selector expressions and bindings for the declared records in the range. Large ranges increase output size and runtime binding work; prefer a compile-time index or keep the range small. Constant indices are folded.", token.span});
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
                    if (tokens[end].text == "[") ++depth;
                    if (tokens[end].text == "]" && --depth == 0) break;
                }
                if (!simpleInteger(next + 1, end)) requireVersion(3, "Array index expressions", tokens[next].span);
                next = end + 1;
            } else if (tokens[next].text == "<") {
                while (next < tokens.size() && tokens[next].text != ">") ++next;
                ++next;
            }
            const auto& instance = tokens[i + 2].text;
            if (instance != "this" && instance != "ancestor" && instance != "sibling" && next + 3 < tokens.size() &&
                tokens[next].text == "." && tokens[next + 2].text == "." &&
                !(tokens[next + 3].text == "present" && next + 4 < tokens.size() && tokens[next + 4].text == ")"))
                requireVersion(5, "Nested field references", tokens[next + 3].span);
        }
    }
}
Token Parser::identifier() {
    static const std::regex pattern("[A-Za-z_][A-Za-z_0-9]*");
    if (!std::regex_match(peek().text, pattern))
        fail("Expected identifier");
    return take();
}
Token Parser::instanceName(bool indexed) {
    auto token = peek();
    if (token.text.starts_with('"')) token.text = string();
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
    static const std::regex valid("[A-Za-z_][A-Za-z_0-9]*");
    if (!std::regex_match(token.text, valid))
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
        auto value = Json::parse(token.text).get<std::string>();
        for (auto& [name, number] : constants) {
            auto key = "${" + name + "}";
            size_t at = 0;
            while ((at = value.find(key, at)) != std::string::npos) {
                auto replacement = std::to_string(number);
                value.replace(at, key.size(), replacement);
                at += replacement.size();
            }
        }
        if (value.find('<') == std::string::npos) return value;
        const auto atSign = value.find('@');
        const auto limit = atSign == std::string::npos ? value.size() : atSign;
        static const std::regex angle("<([A-Za-z_][A-Za-z_0-9]*)>");
        std::string prefix = value.substr(0, limit), expanded;
        size_t cursor = 0;
        for (std::sregex_iterator it(prefix.begin(), prefix.end(), angle), end; it != end; ++it) {
            const auto name = (*it)[1].str();
            if (!constants.contains(name)) continue;
            const auto at = static_cast<size_t>(it->position());
            expanded += prefix.substr(cursor, at - cursor) + std::to_string(constants.at(name));
            cursor = at + static_cast<size_t>(it->length());
        }
        expanded += prefix.substr(cursor);
        return expanded + value.substr(limit);
    } catch (const std::exception&) {
        throw Failure("Invalid JSON string", token.span);
    }
}
int64_t Parser::integer() {
    const bool negative = accept("-");
    auto token = take();
    if (constants.contains(token.text)) {
        if (parameterSources.contains(token.text)) c.result.references.push_back({token.span, parameterSources.at(token.text)});
        else if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
        return (negative ? -1 : 1) * constants.at(token.text);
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
    auto name = identifier();
    expect("=");
    const auto source = peek().span;
    const auto start = position;
    const bool wrapped = accept("!expr");
    if (wrapped) expect("(");
    auto pieces = expression();
    if (wrapped) expect(")");
    if (!simpleInteger(start, position)) requireVersion(2, "Constant arithmetic", source);
    auto evaluated = IntegerExpression(pieces, source).lower(true, true);
    if (!evaluated.is_number_integer())
        throw Failure("Constant declarations require integer arithmetic using earlier constants", source);
    auto number = evaluated.get<int64_t>();
    expect(";");
    if (constants.contains(name.text) || module.structures.contains(name.text))
        throw Failure("Duplicate declaration '" + name.text + "'", name.span);
    constants[name.text] = number;
    module.constants[name.text] = {number, name.span, exported};
    c.result.symbols.push_back({name.text, "constant", std::to_string(number), name.span});
}
void Parser::compilerOptions() {
    expect("!compiler");
    expect("optimize");
    auto option = identifier();
    if (option.text == "disable" || option.text == "max") {
        const bool enabled = option.text == "max";
        module.optimization.fold = enabled;
        module.optimization.constexprExpressions = enabled;
    } else if (option.text == "fold" || option.text == "constexpr") {
        auto setting = identifier();
        if (setting.text != "enable" && setting.text != "disable")
            throw Failure("Expected enable or disable", setting.span);
        if (option.text == "fold") module.optimization.fold = setting.text == "enable";
        else module.optimization.constexprExpressions = setting.text == "enable";
    } else throw Failure("Unknown compiler optimization option '" + option.text + "'", option.span);
    accept(";");
}

bool Parser::carrier() {
    expect("(");
    const auto width = take();
    if (width.text != "24" && width.text != "30")
        throw Failure("Supported carriers: 24bit (color) and 30bit (color plus count)", width.span);
    expect("bit");
    expect(")");
    return width.text == "30";
}
void Parser::structure(bool exported) {
    auto name = identifier();
    Structure s;
    s.name = name.text;
    s.source = name.span;
    s.exported = exported;
    expect("{");
    std::set<std::string> memberNames;
    while (!accept("}")) {
        auto member = identifier();
        if (!memberNames.insert(member.text).second)
            throw Failure("Duplicate member '" + member.text + "'", member.span);
        Field f;
        f.name = member.text;
        f.source = member.span;
        expect(":");
        const auto type = identifier();
        f.kind = type.text;
        if (f.kind == "radix") {
            expect("<");
            f.min = typeInteger();
            expect(",");
            f.max = typeInteger();
            expect(">");
            if (f.min < -1073741824 || f.max > 1073741823 || f.min > f.max)
                throw Failure("Radix bounds must be ordered and fit signed 30-bit field bounds", f.source);
            f.radix = static_cast<uint64_t>(f.max - f.min) + 1;
            if (f.radix > (1u << 30)) throw Failure("Field exceeds the largest transport channel", f.source);
        } else if (f.kind != "ItemSlot" && !module.structures.contains(f.kind))
            throw Failure("Unknown field type '" + f.kind + "'", f.source);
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
        expect(";");
        if (f.scope != "collection" && f.scope != "global")
            throw Failure("Supported source scopes: collection, global", f.source);
        static const std::set<std::string> conditions{
            "always", "once", "visible", "always_when_visible", "visibility_changed", "none"};
        if (!conditions.contains(f.condition))
            throw Failure("Unknown binding condition", f.source);
        if (module.structures.contains(f.kind)) {
            requireVersion(5, "Nested structures", type.span);
            const auto& nested = module.structures.at(f.kind);
            c.result.references.push_back({type.span, nested.source});
            s.nestedTypes[f.name] = {f.kind, f.source};
            s.countCarrier |= nested.countCarrier;
            for (const auto& [path, info] : nested.nestedTypes)
                s.nestedTypes[f.name + "." + path] = info;
            for (auto leaf : nested.fields) {
                leaf.name = f.name + "." + leaf.name;
                if (std::count(leaf.name.begin(), leaf.name.end(), '.') > 128)
                    throw Failure("Maximum nested structure depth exceeded", f.source);
                if (modifiers.contains("collection")) {
                    leaf.collection = f.collection;
                    leaf.explicitCollection = true;
                } else if (!leaf.explicitCollection) leaf.collection.clear();
                if (modifiers.contains("scope")) leaf.scope = f.scope;
                if (modifiers.contains("condition")) leaf.condition = f.condition;
                s.fields.push_back(std::move(leaf));
                if (s.fields.size() > 100000)
                    throw Failure("Structure expansion exceeds 100000 fields", f.source);
            }
        } else s.fields.push_back(f);
    }
    bool hasCarrier = false;
    while (peek().text == "!collection" || peek().text == "!pack_aggressive" || peek().text == "!aggressive" ||
           peek().text == "!pack_sequential_radixes" || peek().text == "!carrier") {
        auto modifier = take();
        if (modifier.text == "!collection") {
            expect("(");
            s.collection = string();
            s.explicitCollection = true;
            expect(")");
        } else if (modifier.text == "!carrier") {
            if (hasCarrier) throw Failure("Duplicate carrier modifier", modifier.span);
            s.countCarrier = carrier();
            hasCarrier = true;
        } else
            s.aggressive = modifier.text == "!pack_aggressive" || modifier.text == "!aggressive";
    }
    accept(";");
    pack(s, c.options.payloadCapacity);
    if (module.structures.contains(s.name) || constants.contains(s.name))
        throw Failure("Duplicate structure '" + s.name + "'", s.source);
    c.result.symbols.push_back({s.name, "structure", std::to_string(s.slots) + " slots", s.source});
    for (const auto& [path, info] : s.nestedTypes)
        c.result.symbols.push_back({s.name + "." + path, "field", info.first + "; embedded structure", info.second});
    for (auto& f : s.fields)
        c.result.symbols.push_back({s.name + "." + f.name, "field",
                                    f.kind + (f.kind == "radix" ? "<" + std::to_string(f.min) + ", " +
                                        std::to_string(f.max) + ">; inclusive bounds; base " + std::to_string(f.radix) : "") +
                                    "; collection " + f.collection + "; scope " + f.scope + "; condition " + f.condition +
                                    "; slot offset " + std::to_string(f.slot) + "; multiplier " + std::to_string(f.multiplier),
                                    f.source});
    module.structures[s.name] = std::move(s);
}
int64_t Parser::typeInteger() {
    const auto source = peek().span;
    const auto start = position;
    const bool wrapped = accept("!expr");
    if (wrapped) expect("(");
    // '>' closes the type argument instead of becoming a comparison operator.
    auto parts = expression(wrapped ? 0 : 4);
    if (wrapped) expect(")");
    if (!simpleInteger(start, position)) requireVersion(5, "Radix type-parameter expressions", source);
    const auto result = IntegerExpression(parts, source).lower(true, true);
    if (!result.is_number_integer())
        throw Failure("Type parameters require compile-time integer arithmetic using earlier constants", source);
    return result.get<int64_t>();
}
void Parser::controlTemplate() {
    const auto start = position;
    auto directive = expect("!template");
    expect("<");
    ControlTemplate declaration;
    std::set<std::string> names;
    if (!accept(">")) {
        do {
            const auto type = identifier();
            if (type.text != "integer") throw Failure("Template parameter type must be integer", type.span);
            auto parameter = identifier();
            if (!names.insert(parameter.text).second) throw Failure("Duplicate template parameter", parameter.span);
            declaration.parameters.push_back(parameter);
        } while (accept(","));
        expect(">");
    }
    auto key = take();
    if (!key.text.starts_with('"')) throw Failure("Expected control declaration after !template", key.span);
    declaration.key = Json::parse(key.text).get<std::string>();
    const auto name = declaration.key.substr(0, declaration.key.find('@'));
    static const std::regex valid("[A-Za-z_][A-Za-z_0-9]*");
    if (!std::regex_match(name, valid)) throw Failure("Template control name must be an identifier", key.span);
    expect(":");
    if (peek().text != "{") fail("Template control body must be an object");
    declaration.body = position;
    int nesting = 0;
    do {
        const auto token = take();
        if (token.text.empty()) throw Failure("Unterminated template control", directive.span);
        if (token.text == "{") ++nesting;
        if (token.text == "}") --nesting;
    } while (nesting > 0);
    declaration.end = position;
    declaration.keySource = key.span;
    declaration.source = {key.span.file, key.span.begin + 1, key.span.begin + 1 + name.size()};
    declaration.constants = constants;
    if (templates.contains(name)) throw Failure("Duplicate template control: " + name, key.span);
    c.result.symbols.push_back({name, "template", std::to_string(declaration.parameters.size()) + " integer parameters", declaration.source});
    for (const auto& parameter : declaration.parameters)
        c.result.symbols.push_back({name + "." + parameter.text, "template parameter", "integer", parameter.span});
    // Index authored parameter uses before expansion, including unused templates.
    for (const auto& parameter : declaration.parameters) {
        for (size_t i = declaration.body; i < declaration.end; ++i) {
            const auto& token = tokens[i];
            if (token.text == parameter.text) {
                if (i > 0 && tokens[i - 1].text == "!for")
                    throw Failure("Loop index cannot shadow a template parameter", token.span);
                c.result.references.push_back({token.span, parameter.span});
            } else if (token.text.starts_with('"')) {
                for (const auto& marker : {"${" + parameter.text + "}", "<" + parameter.text + ">"}) {
                    size_t cursor = 0;
                    while ((cursor = token.text.find(marker, cursor)) != std::string::npos) {
                        const auto begin = token.span.begin + cursor + (marker.starts_with("${") ? 2 : 1);
                        c.result.references.push_back({{token.span.file, begin, begin + parameter.text.size()}, parameter.span});
                        cursor += marker.size();
                    }
                }
            }
        }
    }
    templateEnds[start] = position;
    templates.emplace(name, std::move(declaration));
}
void Parser::discoverTemplates() {
    const auto saved = position;
    int nesting = 0;
    for (; position < tokens.size() && !peek().text.empty(); ++position) {
        if (nesting == 1 && peek().text == "!template") {
            controlTemplate();
            --position;
            continue;
        }
        if (nesting == 1 && peek().text == "\"namespace\"" &&
            position + 2 < tokens.size() && tokens[position + 1].text == ":" && tokens[position + 2].text.starts_with('"'))
            currentNamespace = Json::parse(tokens[position + 2].text).get<std::string>();
        if (peek().text == "{") ++nesting;
        if (peek().text == "}" && --nesting == 0) break;
    }
    position = saved;
}
std::string Parser::specializeKey(std::string key, const SourceSpan& source) {
    const auto at = key.find('@');
    if (at == std::string::npos) return key;
    const auto reference = key.substr(at + 1);
    auto original = std::find_if(tokens.begin(), tokens.end(), [&](const Token& token) { return token.span.begin == source.begin; });
    const auto rawAt = original == tokens.end() ? at + 1 : original->text.find('@');
    const auto referenceBegin = source.begin + rawAt + 1;
    const auto angle = reference.find('<');
    if (angle == std::string::npos) {
        auto name = reference;
        if (name.starts_with(currentNamespace + ".")) name.erase(0, currentNamespace.size() + 1);
        if (templates.contains(name)) throw Failure("Template control requires explicit <...> arguments: " + name, source);
        return key;
    }
    if (!reference.ends_with('>')) throw Failure("Unterminated template arguments", source);
    auto name = reference.substr(0, angle);
    const auto dot = name.find('.');
    std::string prefix;
    if (dot != std::string::npos) {
        if (name.substr(0, dot) != currentNamespace) throw Failure("Template must belong to this document's namespace", source);
        prefix = name.substr(0, dot + 1);
        name.erase(0, dot + 1);
    }
    auto argumentsText = reference.substr(angle + 1, reference.size() - angle - 2);
    const auto argumentsTokens = lex(source.file, argumentsText);
    std::vector<int64_t> arguments;
    size_t cursor = 0;
    while (!argumentsTokens[cursor].text.empty()) {
        bool negative = argumentsTokens[cursor].text == "-";
        if (negative) ++cursor;
        const auto argumentToken = argumentsTokens[cursor++];
        const auto token = argumentToken.text;
        if (parameterSources.contains(token)) {
            const auto base = referenceBegin + angle + 1;
            c.result.references.push_back({{source.file, base + argumentToken.span.begin, base + argumentToken.span.end}, parameterSources.at(token)});
        }
        int64_t number;
        if (constants.contains(token)) number = constants.at(token);
        else {
            try {
                size_t used = 0;
                number = std::stoll((negative ? "-" : "") + token, &used);
                if (used != token.size() + (negative ? 1 : 0)) throw std::invalid_argument("integer");
                negative = false;
            } catch (...) { throw Failure("Template arguments must be integer literals or compile-time constants: " + token, source); }
        }
        if (negative) {
            if (number == INT64_MIN) throw Failure("Template integer argument overflow", source);
            number = -number;
        }
        arguments.push_back(number);
        if (argumentsTokens[cursor].text.empty()) break;
        if (argumentsTokens[cursor++].text != "," || argumentsTokens[cursor].text.empty())
            throw Failure("Expected comma between template arguments", source);
    }
    return key.substr(0, at + 1) + prefix + specialize(name, arguments, {source.file, referenceBegin + prefix.size(), referenceBegin + prefix.size() + name.size()});
}
std::string Parser::specialize(const std::string& name, const std::vector<int64_t>& arguments, const SourceSpan& source) {
    auto found = templates.find(name);
    if (found == templates.end()) throw Failure("Unknown template control: " + name, source);
    const auto& declaration = found->second;
    if (arguments.size() != declaration.parameters.size()) throw Failure("Template argument count mismatch for " + name, source);
    std::string signature = name;
    for (const auto argument : arguments) signature += ":" + std::to_string(argument);
    if (specializing.contains(signature) || specializing.size() >= 100)
        throw Failure("Recursive template specialization: " + name, source);
    c.result.references.push_back({source, declaration.source});
    if (specializations.contains(signature)) return specializations.at(signature);
    if (specializations.size() >= 10000) throw Failure("Template specialization limit exceeded", source);
    const auto generatedName = name + "__jx_template_" + std::to_string(specializations.size());
    specializations[signature] = generatedName;
    specializing.insert(signature);
    const auto savedPosition = position;
    const auto savedConstants = constants;
    const auto savedParameters = parameterSources;
    constants = declaration.constants;
    parameterSources.clear();
    for (size_t i = 0; i < arguments.size(); ++i) {
        constants[declaration.parameters[i].text] = arguments[i];
        parameterSources[declaration.parameters[i].text] = declaration.parameters[i].span;
    }
    const auto inheritedKey = specializeKey(declaration.key, declaration.keySource);
    const auto at = inheritedKey.find('@');
    const auto outputKey = generatedName + (at == std::string::npos ? "" : inheritedKey.substr(at));
    position = declaration.body;
    generatedTemplates[outputKey] = value("/" + pointerKey(outputKey), 1);
    position = savedPosition;
    constants = savedConstants;
    parameterSources = savedParameters;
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
        expect(")"); expect("-"); expect(">");
        const auto old = constants.find(parameter.text);
        const bool shadowed = old != constants.end();
        const auto previous = shadowed ? old->second : 0;
        const auto savedParameters = parameterSources;
        parameterSources[parameter.text] = parameter.span;
        c.result.symbols.push_back({parameter.text, "alias parameter", "integer range index", parameter.span});
        constants[parameter.text] = index;
        name = string();
        parameterSources = savedParameters;
        if (shadowed) constants[parameter.text] = previous;
        else constants.erase(parameter.text);
    } else name = string();
    expect(")");
    if (!std::regex_match(name, std::regex("[A-Za-z_][A-Za-z_0-9]*")))
        throw Failure("Alias must be an identifier after interpolation", begin.span);
    return name;
}
Json Parser::rangedUse(const std::string& path, size_t firstIndex) {
    const auto begin = expect("!use");
    expect("in"); expect("range"); expect("(");
    const auto first = integer();
    int64_t start = 0, end = first, step = 1;
    if (accept(",")) {
        start = first; end = integer();
        if (accept(",")) step = integer();
    }
    expect(")");
    if (step <= 0 || start < 0 || end < start || end > 1000000 ||
        (end - start) / step + ((end - start) % step != 0) > 10000)
        fail("range requires 0 <= start <= end <= 1000000, positive step and at most 10000 iterations");
    const auto type = identifier();
    if (!module.structures.contains(type.text)) throw Failure("Unknown structure: " + type.text, type.span);
    expect("as"); const auto name = identifier(); expect("["); expect("]");
    arrayDeclarations[name.text].push_back(name.span);
    auto& array = module.instanceArrays[name.text];
    if (!array.type.empty() && array.type != type.text)
        throw Failure("An instance array must use the same structure type", name.span);
    array.type = type.text;
    array.source = name.span;
    c.result.symbols.push_back({name.text, "instance array", type.text, name.span});
    Json allocation;
    if (accept("at")) { expect("("); allocation = allocationExpression(); expect(")"); }
    const auto aliasStart = position;
    const bool hasAlias = peek().text == "!alias";
    if (hasAlias) alias(true, start); // Validate even an empty range.
    const auto aliasEnd = position;
    const auto source = SourceSpan{begin.span.file, begin.span.begin, tokens.at(position - 1).span.end};
    Json items = Json::array();
    for (auto i = start; i < end; i += std::min(step, end - i)) {
        if (++expandedValues > 100000) throw Failure("Expansion exceeds 100000 values", source);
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
            if (!module.structures.contains(type.text)) throw Failure("Unknown structure: " + type.text, type.span);
            item["start"] = {{"operation", "+"}, {"left", allocation},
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
    if (context != "this" && accept("(")) { control = string(); expect(")"); }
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
    if (!name.empty() && name.front() == prefix) name.erase(0, 1);
    if (!std::regex_match(name, std::regex("[A-Za-z_][A-Za-z_0-9]*")))
        throw Failure("Local reference name must be an identifier with its optional matching prefix", nameSource);
    begin.span.end = tokens.at(position - 1).span.end;
    Json result = {{"__jx", "ref"}, {"local", space.text}, {"context", context},
        {"member", name}, {"context_source", spanJson(contextSource)},
        {"member_source", spanJson(nameSource)}, {"source", spanJson(begin.span)}};
    if (!control.empty()) result["control"] = control;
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
    if (accept("[")) {
        arrayReferences.emplace_back(instance.text, instance.span);
        if (++indexDepth > 128) fail("Maximum reference index depth exceeded");
        const auto source = peek().span;
        if (accept("!expandrange") || accept("!compiledrange")) {
            expect("(");
            index = expression();
            expect(",");
            const auto minimum = integer();
            expect(",");
            const auto maximum = integer();
            expect(")");
            if (minimum < 0 || maximum < minimum || maximum > 1000000)
                throw Failure("!expandrange requires 0 <= minimum <= maximum <= 1000000 (maximum exclusive)", source);
            range = Json::array({minimum, maximum});
        } else index = expression();
        index = IntegerExpression(index, source).lower(true, true);
        if (!index.is_number_integer()) requireVersion(3, "Runtime array selection", source);
        --indexDepth;
        expect("]");
        if (index.is_number_integer() && range.is_null()) {
            instance.text += "_" + std::to_string(index.get<int64_t>());
            index = nullptr;
        } else if (index.is_number_integer()) index = Json::array({std::to_string(index.get<int64_t>())});
    }
    expect(".");
    auto member = identifier();
    bool present = false;
    while (accept(".")) {
        const auto segment = identifier();
        if (segment.text == "present" && peek().text == ")") { present = true; break; }
        requireVersion(5, "Nested field references", segment.span);
        member.text += "." + segment.text;
        member.span.end = segment.span.end;
    }
    auto end = expect(")");
    begin.span.end = end.span.end;
    Json result = {{"__jx", "ref"},
            {"instance", instance.text},
            {"member", member.text},
            {"member_source", spanJson(member.span)},
            {"present", present},
            {"source", spanJson(begin.span)}};
    if (!index.is_null()) result["index"] = std::move(index);
    if (!range.is_null()) result["range"] = std::move(range);
    return result;
}
Json Parser::slotMetadata() {
    auto begin = take();
    expect("(");
    auto field = reference();
    auto end = expect(")");
    begin.span.end = end.span.end;
    if (field.contains("local"))
        throw Failure(begin.text + " requires a structure field; local values have no collection slot", begin.span);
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
        if (op == "-" && !peek().text.empty() && std::isdigit(static_cast<unsigned char>(peek().text.front()))) {
            parts.push_back("-" + take().text);
        } else {
            parts.push_back("(");
            if (op == "-") parts.push_back("0");
            parts.push_back(op);
            for (auto& part : expression(6, depth + 1)) parts.push_back(part);
            parts.push_back(")");
        }
    } else if (peek().text == "!indexof" || peek().text == "!collectionof")
        parts.push_back(slotMetadata());
    else if (peek().text == "!ref")
        parts.push_back(reference());
    else if (indexDepth && (peek().text == "this" || peek().text == "ancestor" || peek().text == "sibling"))
        parts.push_back(localReference());
    else if (peek().text == "!sizeof" || peek().text == "!offsetof")
        parts.push_back({{"__jx", "static"}, {"value", allocationExpression(3)}});
    else {
        auto token = take();
        if (constants.contains(token.text)) {
            if (parameterSources.contains(token.text)) c.result.references.push_back({token.span, parameterSources.at(token.text)});
        else if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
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
        auto type = identifier();
        expect(">");
        if (!module.structures.contains(type.text))
            throw Failure("Unknown structure '" + type.text + "'", type.span);
        const auto& structure = module.structures.at(type.text);
        value = structure.slots;
        c.result.references.push_back({type.span, structure.source});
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
    if (depth > 128)
        fail("Maximum nesting depth exceeded");
    if (++expandedValues > 100000)
        fail("Expansion exceeds 100000 values");
    const auto begin = peek().span;
    if (peek().text == "!ref" || peek().text == "!indexof" || peek().text == "!collectionof" ||
        peek().text == "!expr" || peek().text == "!use" || peek().text == "!packgroup")
        module.directives.insert(path);
    Json result;
    if (peek().text == "{" && path.empty()) discoverTemplates();
    if (accept("{")) {
        result = Json::object();
        while (!accept("}")) {
            if (peek().text == "!template") {
                if (!path.empty()) fail("Control templates must be declared at the document root");
                position = templateEnds.at(position);
                if (accept("}")) break;
                expect(",");
                continue;
            }
            auto keySource = peek().span;
            auto key = specializeKey(string(), keySource);
            expect(":");
            if (result.contains(key))
                throw Failure("Duplicate object key '" + key + "'", keySource);
            module.declarations[path + "/" + pointerKey(key)] = keySource;
            result[key] = value(path + "/" + pointerKey(key), depth + 1);
            if (path.empty() && key == "namespace" && result[key].is_string()) currentNamespace = result[key].get<std::string>();
            if (accept("}"))
                break;
            expect(",");
        }
    } else if (accept("[")) {
        result = Json::array();
        while (!accept("]")) {
            if (peek().text == "!use" && tokens.at(position + 1).text == "in") {
                auto items = rangedUse(path, result.size());
                for (auto& item : items) result.push_back(std::move(item));
            } else if (accept("!for")) {
                auto variable = identifier();
                expect("in");
                expect("range");
                expect("(");
                auto first = integer(), start = int64_t{0}, end = first, step = int64_t{1};
                if (accept(",")) {
                    start = first;
                    end = integer();
                    if (accept(","))
                        step = integer();
                }
                expect(")");
                if (step <= 0 || start < 0 || end < start || end > 1000000 || (end - start) / step > 10000)
                    fail("range requires 0 <= start <= end <= 1000000, positive step and at most 10000 "
                         "iterations");
                auto old = constants.find(variable.text);
                const bool shadowed = old != constants.end();
                const auto previous = shadowed ? old->second : 0;
                const auto body = position;
                if (start == end) {
                    constants[variable.text] = start;
                    value(path + "/" + std::to_string(result.size()), depth + 1);
                }
                for (auto i = start; i < end; i += std::min(step, end - i)) {
                    position = body;
                    constants[variable.text] = i;
                    result.push_back(value(path + "/" + std::to_string(result.size()), depth + 1));
                }
                if (shadowed)
                    constants[variable.text] = previous;
                else
                    constants.erase(variable.text);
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
    else if (peek().text == "!sizeof" || peek().text == "!offsetof") {
        module.directives.insert(path);
        result = {{"__jx", "static"}, {"value", allocationExpression(3)}};
    }
    else if (accept("!expr")) {
        expect("(");
        auto pieces = expression();
        expect(")");
        result = {{"__jx", "expr"}, {"pieces", pieces}, {"source", spanJson(begin)}};
    } else if (accept("!packgroup")) {
        auto name = instanceName();
        result = {{"__jx", "packgroup"}, {"name", name.text}, {"source", spanJson(name.span)}};
        if (accept("at")) {
            expect("("); result["start"] = allocationExpression(); expect(")");
        }
        bool aggressive = false, hasCarrier = false;
        while (peek().text == "!pack_aggressive" || peek().text == "!aggressive" || peek().text == "!carrier" || peek().text == "!alias") {
            const auto modifier = take();
            if (modifier.text == "!pack_aggressive" || modifier.text == "!aggressive") {
                if (aggressive) throw Failure("Duplicate packing modifier", modifier.span);
                aggressive = true;
            } else if (modifier.text == "!alias") {
                if (result.contains("alias")) throw Failure("Duplicate alias modifier", modifier.span);
                --position;
                result["alias"] = alias();
            } else {
                if (hasCarrier) throw Failure("Duplicate carrier modifier", modifier.span);
                result["count_carrier"] = carrier();
                hasCarrier = true;
            }
        }
        result["aggressive"] = aggressive;
        result["members"] = value(path + "/members", depth + 1);
        if (!result["members"].is_array() || result["members"].empty())
            throw Failure("Pack group requires a nonempty array of !use instances", name.span);
    } else if (accept("!use")) {
        auto type = identifier();
        auto name = accept("as") ? instanceName() : type;
        result = {{"__jx", "use"}, {"type", type.text}, {"name", name.text}, {"source", spanJson(name.span)}};
        if (accept("at")) {
            expect("(");
            result["start"] = allocationExpression();
            expect(")");
        }
        if (peek().text == "!alias") result["alias"] = alias();
    } else if (peek().text.starts_with('"'))
        result = string();
    else if (constants.contains(peek().text)) {
        auto token = take();
        if (parameterSources.contains(token.text)) c.result.references.push_back({token.span, parameterSources.at(token.text)});
        else if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
        result = constants.at(token.text);
    }
    else {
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
    languageHeader();
    while (peek().text.starts_with("!")) {
        if (peek().text == "!compiler")
            compilerOptions();
        else if (peek().text == "!emitlayout")
            emitLayout();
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
                auto source = c.options.resolveImport(pathToken.span.file, path);
                imported = c.load(source.id, source.text);
                requireVersion(imported.languageVersion, "Importing '" + path + "'", pathToken.span);
            } catch (const Failure&) {
                throw;
            } catch (const std::exception& e) {
                throw Failure(e.what(), pathToken.span);
            }
            for (auto& name : names) {
                if (module.structures.contains(name.text) || constants.contains(name.text))
                    throw Failure("Duplicate import", name.span);
                if (auto entry = imported.constants.find(name.text);
                    entry != imported.constants.end() && entry->second.exported) {
                    module.constants[name.text] = entry->second;
                    module.constants[name.text].exported = false;
                    constants[name.text] = entry->second.value;
                    c.result.references.push_back({name.span, entry->second.source});
                    continue;
                }
                auto found = imported.structures.find(name.text);
                if (found == imported.structures.end() || !found->second.exported)
                    throw Failure("Structure is not exported: " + name.text, name.span);
                if (module.structures.contains(name.text))
                    throw Failure("Duplicate import", name.span);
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
            else {
                expect("!structure");
                structure(exported);
            }
        }
    }
    if (!peek().text.empty())
        module.document = value("");
    for (auto it = generatedTemplates.begin(); it != generatedTemplates.end(); ++it) {
        if (module.document.contains(it.key())) throw Failure("Generated template name collides with a control: " + it.key(), {});
        module.document[it.key()] = it.value();
    }
    while (peek().text == "!emitlayout")
        emitLayout();
    if (!peek().text.empty())
        fail("Unexpected content after document");
    if (!module.document.is_object())
        fail("UI document must be an object");
    for (const auto& [name, source] : arrayReferences)
        if (arrayDeclarations.contains(name) && arrayDeclarations.at(name).size() == 1)
            c.result.references.push_back({source, arrayDeclarations.at(name).front()});
    return module;
}
} // namespace bedrock::jsonui::detail
