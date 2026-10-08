#include "Internal.hpp"
#include <algorithm>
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
    Token instanceName();
    std::string string();
    int64_t integer();
    void structure(bool exported);
    void constant(bool exported);
    void emitLayout();
    Json value(const std::string& path, size_t depth = 0);
    Json reference();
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
Token Parser::identifier() {
    static const std::regex pattern("[A-Za-z_][A-Za-z_0-9]*");
    if (!std::regex_match(peek().text, pattern))
        fail("Expected identifier");
    return take();
}
Token Parser::instanceName() {
    if (!peek().text.starts_with('"'))
        return identifier();
    auto token = peek();
    token.text = string();
    static const std::regex valid("[A-Za-z_][A-Za-z_0-9]*");
    if (!std::regex_match(token.text, valid))
        throw Failure("Instance name must be an identifier after interpolation", token.span);
    return token;
}
std::string Parser::string() {
    if (peek().text.empty() || peek().text.front() != '"')
        fail("Expected string");
    auto token = take();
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
        return value;
    } catch (const std::exception&) {
        throw Failure("Invalid JSON string", token.span);
    }
}
int64_t Parser::integer() {
    const bool negative = accept("-");
    auto token = take();
    if (constants.contains(token.text)) {
        if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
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
    auto number = integer();
    expect(";");
    if (constants.contains(name.text) || module.structures.contains(name.text))
        throw Failure("Duplicate declaration '" + name.text + "'", name.span);
    constants[name.text] = number;
    module.constants[name.text] = {number, name.span, exported};
    c.result.symbols.push_back({name.text, "constant", std::to_string(number), name.span});
}
void Parser::structure(bool exported) {
    auto name = identifier();
    Structure s;
    s.name = name.text;
    s.source = name.span;
    s.exported = exported;
    expect("{");
    while (!accept("}")) {
        auto member = identifier();
        Field f;
        f.name = member.text;
        f.source = member.span;
        expect(":");
        f.kind = identifier().text;
        if (f.kind == "radix") {
            expect("<");
            f.min = integer();
            expect(",");
            f.max = integer();
            expect(">");
            if (f.min < -16777216 || f.max > 16777215 || f.min > f.max)
                throw Failure("Radix bounds must be ordered and fit the 24-bit transport", f.source);
            f.radix = static_cast<uint64_t>(f.max - f.min) + 1;
            if (f.radix > c.options.payloadCapacity)
                throw Failure("Field exceeds payload capacity", f.source);
        } else if (f.kind != "ItemSlot")
            throw Failure("Unknown field type '" + f.kind + "'", f.source);
        std::set<std::string> modifiers;
        while (accept(",")) {
            auto modifier = identifier();
            if (!modifiers.insert(modifier.text).second)
                throw Failure("Duplicate modifier", modifier.span);
            expect("(");
            if (modifier.text == "collection")
                f.collection = string();
            else if (modifier.text == "scope")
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
        if (std::any_of(s.fields.begin(), s.fields.end(), [&](auto& a) { return a.name == f.name; }))
            throw Failure("Duplicate member '" + f.name + "'", f.source);
        s.fields.push_back(f);
    }
    while (peek().text == "!collection" || peek().text == "!pack_aggressive" ||
           peek().text == "!pack_sequential_radixes") {
        auto modifier = take();
        if (modifier.text == "!collection") {
            expect("(");
            s.collection = string();
            expect(")");
        } else
            s.aggressive = modifier.text == "!pack_aggressive";
    }
    accept(";");
    pack(s, c.options.payloadCapacity);
    if (module.structures.contains(s.name) || constants.contains(s.name))
        throw Failure("Duplicate structure '" + s.name + "'", s.source);
    c.result.symbols.push_back({s.name, "structure", std::to_string(s.slots) + " slots", s.source});
    for (auto& f : s.fields)
        c.result.symbols.push_back({s.name + "." + f.name, "field",
                                    f.kind + "; slot offset " + std::to_string(f.slot) + "; multiplier " +
                                        std::to_string(f.multiplier),
                                    f.source});
    module.structures[s.name] = std::move(s);
}
Json Parser::reference() {
    auto begin = expect("!ref");
    expect("(");
    auto instance = instanceName();
    expect(".");
    auto member = identifier();
    bool present = false;
    if (accept(".")) { expect("present"); present = true; }
    auto end = expect(")");
    begin.span.end = end.span.end;
    return {{"__jx", "ref"},
            {"instance", instance.text},
            {"member", member.text},
            {"present", present},
            {"source", spanJson(begin.span)}};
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
        parts.push_back("(");
        if (op == "-")
            parts.push_back("0");
        parts.push_back(op);
        for (auto& part : expression(6, depth + 1))
            parts.push_back(part);
        parts.push_back(")");
    } else if (peek().text == "!ref")
        parts.push_back(reference());
    else if (peek().text == "!sizeof" || peek().text == "!offsetof")
        parts.push_back({{"__jx", "static"}, {"value", allocationExpression(3)}});
    else {
        auto token = take();
        if (constants.contains(token.text)) {
            if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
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
    if (peek().text == "!ref" || peek().text == "!expr" || peek().text == "!use" || peek().text == "!packgroup")
        module.directives.insert(path);
    Json result;
    if (accept("{")) {
        result = Json::object();
        while (!accept("}")) {
            auto keySource = peek().span;
            auto key = string();
            expect(":");
            if (result.contains(key))
                throw Failure("Duplicate object key '" + key + "'", keySource);
            result[key] = value(path + "/" + pointerKey(key), depth + 1);
            if (accept("}"))
                break;
            expect(",");
        }
    } else if (accept("[")) {
        result = Json::array();
        while (!accept("]")) {
            if (accept("!for")) {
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
                for (auto i = start; i < end; i += step) {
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
    } else if (peek().text == "!ref")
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
        expect("!pack_aggressive");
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
    } else if (peek().text.starts_with('"'))
        result = string();
    else if (constants.contains(peek().text)) {
        auto token = take();
        if (module.constants.contains(token.text)) c.result.references.push_back({token.span, module.constants.at(token.text).source});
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
    while (peek().text.starts_with("!")) {
        if (peek().text == "!emitlayout")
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
    while (peek().text == "!emitlayout")
        emitLayout();
    if (!peek().text.empty())
        fail("Unexpected content after document");
    if (!module.document.is_object())
        fail("UI document must be an object");
    return module;
}
} // namespace bedrock::jsonui::detail
