#pragma once
#include "BedrockJsonUI/Compiler.hpp"
#include <map>
#include <set>
#include <stdexcept>
namespace bedrock::jsonui::detail {
struct Failure : std::runtime_error {
    SourceSpan span;
    Failure(std::string message, SourceSpan source) : std::runtime_error(message), span(std::move(source)) {}
};
struct Token {
    std::string text;
    SourceSpan span;
};
struct Field {
    std::string name, kind, collection, scope = "collection", condition = "always", channel = "color";
    int64_t min = 0, max = 0;
    uint64_t radix = 1, multiplier = 1, slot = 0;
    SourceSpan source;
    bool explicitCollection = false;
};
struct Structure {
    std::string name, collection = "container_items";
    std::vector<Field> fields;
    SourceSpan source;
    bool exported = false, aggressive = false, countCarrier = false;
    bool explicitCollection = false;
    std::map<std::string, std::pair<std::string, SourceSpan>> nestedTypes;
    uint64_t slots = 0;
};
struct LayoutSelection {
    std::string control;
    SourceSpan source;
};
struct LayoutEmission {
    std::vector<LayoutSelection> selections;
    std::string destination;
    SourceSpan source;
};
struct Constant {
    int64_t value;
    SourceSpan source;
    bool exported;
};
struct Optimization {
    bool fold = true, constexprExpressions = true;
};
struct Module {
    int languageVersion = 0;
    Optimization optimization;
    std::map<std::string, Constant> constants;
    std::map<std::string, Structure> structures;
    struct InstanceArray {
        std::string type;
        SourceSpan source;
        std::vector<std::pair<int64_t, std::string>> members;
    };
    std::map<std::string, InstanceArray> instanceArrays;
    Json document = Json::object();
    std::map<std::string, SourceSpan> declarations;
    std::set<std::string> directives; // Provenance distinguishes syntax nodes from ordinary JSON objects.
    std::vector<LayoutEmission> emissions;
};
struct Context {
    Options options;
    Result result;
    std::map<std::string, Module> modules;
    std::set<std::string> loading;
    std::map<std::string, SourceSpan> instanceSources;
    Module load(const std::string& file, const std::string& text);
};
std::string pointerKey(std::string s);
std::string nativeMember(const std::string& name);
Json spanJson(const SourceSpan& span);
SourceSpan getSpan(const Json& value);
std::vector<Token> lex(const std::string& file, const std::string& text);
void pack(Structure& structure, uint64_t capacity);
void packFree(Structure& structure, uint64_t capacity);
uint64_t channelCapacity(const Field& field, uint64_t colorCapacity);
void lower(Context& context, Module& module);
void emitLayouts(Context& context, const Module& module);
void fingerprint(Json& layout);
std::string controlPath(const std::string& pointer);
} // namespace bedrock::jsonui::detail
