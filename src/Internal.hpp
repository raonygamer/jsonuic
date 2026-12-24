#pragma once
#include "jsonuic/Compiler.hpp"
#include <map>
#include <set>
#include <stdexcept>
namespace jsonuic::detail {
// No clocks or allocations when profiling is disabled. Scope exits are reported
// on early returns and compiler failures as well as the successful path.
class ProfileScope {
    const Options& options;
    const char* name;

public:
    ProfileScope(const Options& options, const char* name) : options(options), name(name) {
        if (options.onProfile)
            options.onProfile(name, true);
    }
    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;
    void step(const char* next) {
        if (options.onProfile) {
            options.onProfile(name, false);
            options.onProfile(next, true);
        }
        name = next;
    }
    ~ProfileScope() {
        if (options.onProfile)
            options.onProfile(name, false);
    }
};
inline constexpr uint64_t SlotCapacity = uint64_t{1} << 32;
struct Failure : std::runtime_error {
    SourceSpan span;
    Failure(std::string message, SourceSpan source) : std::runtime_error(message), span(std::move(source)) {}
};
struct Token {
    std::string text;
    SourceSpan span;
};
struct EnumMember {
    int64_t value;
    SourceSpan source;
    size_t ordinal = 0;
};
struct Enumeration {
    std::string name;
    int64_t min = 0, max = 0;
    SourceSpan source;
    bool exported = false;
    std::map<std::string, EnumMember> members;
};
struct Field {
    std::string name, kind, collection, scope = "collection", condition = "always";
    int64_t min = 0, max = 0;
    uint64_t radix = 1, multiplier = 1, slot = 0;
    SourceSpan source;
    bool explicitCollection = false;
    Json enumInfo;
    Json transform;
    std::vector<std::pair<SourceSpan, std::string>> transformReferences;
    // Binding transport: absolute frame offset and width; heap entry index for ResizableString.
    uint64_t offset = 0, width = 0;
    int64_t heap = -1;
    std::string section;
    // ResizableArray (kind "array"): the row's fields with row-relative names; max is the row limit.
    std::vector<Field> rows;
    // Variant<Base> payload, keyed by the inherited Type enum member.
    std::map<std::string, std::vector<Field>> variants;
};
struct Structure {
    std::string name, collection = "container_items";
    std::vector<Field> fields;
    SourceSpan source;
    bool exported = false, aggressive = false;
    bool explicitCollection = false;
    std::map<std::string, std::pair<std::string, SourceSpan>> nestedTypes;
    std::map<std::string, int64_t> arrays;
    std::map<std::string, SourceSpan> arraySources;
    uint64_t slots = 0; // Binding transport: the fixed frame size in bytes.
    std::string transport = "ItemSlot", binding;
    bool explicitTransport = false;
    Json frame; // Binding transport layout: a language 9 frame or a language 10 packet.
    Json members = Json::array();
    std::vector<std::string> bases;
    bool packet = false; // Language 10: header, heap size, frames, then the shared heap.
};
inline constexpr uint64_t FrameCeiling = 32768;
inline constexpr int FrameVersion = 1;
inline bool textField(const Field& field) {
    return field.kind == "string" || field.kind == "heap";
}
inline bool arrayField(const Field& field) {
    return field.kind == "array";
}
uint64_t decimalDigits(uint64_t value);
void frameLayout(Structure& structure);
void packetLayout(Structure& structure, int languageVersion, bool frameHeaps, bool frameRecords);
std::vector<std::string> validateFrame(const Structure& structure);
std::vector<std::string> validatePacket(const Structure& structure);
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
    Json value;
    SourceSpan source;
    bool exported;
    std::string elementEnum = {}; // Element type of a reflected enum array.
};
struct Optimization {
    bool fold = true, constexprExpressions = true, bindings = true, trees = true, payloads = true;
    bool decoders = true, relays = true, placement = true;
    bool names = true; // All optimization passes are enabled by default.
};
struct BuiltinAlias {
    std::string target;
    SourceSpan source;
    bool exported = false;
};
// A control template whose parameters are all Instance<S> compiles once into a
// native definition. Sites pass each instance's control name in a $variable.
struct TemplateSignature {
    struct Parameter {
        std::string name, structure;
        SourceSpan structureSource;
    };
    std::string name, nameSpace;
    std::vector<Parameter> parameters;
    SourceSpan source;
    Json requirements = Json::array();
};
struct Module {
    int languageVersion = 0;
    Optimization optimization;
    bool verbose = false;
    std::set<std::string> privateProperties, privateVariables;
    std::map<std::string, Constant> constants;
    std::map<std::string, Structure> structures;
    std::map<std::string, Enumeration> enumerations;
    std::map<std::string, BuiltinAlias> builtinAliases;
    struct InstanceArray {
        std::string type;
        SourceSpan source;
        std::vector<std::pair<int64_t, std::string>> members;
    };
    std::map<std::string, InstanceArray> instanceArrays;
    std::map<std::string, std::string> templateSpecializations;
    std::map<std::string, TemplateSignature> templates;
    // Control pointer -> Instance arguments its key passes ({variable, instance|forward,
    // structure, structure_source, source}). Lowering checks ancestry and sets the variables.
    std::map<std::string, Json> instanceArguments;
    // Definition name ("name", or "ns.name" when imported) -> [{condition, message, text, source}].
    std::map<std::string, Json> requirements;
    // Definition name -> structure declarations its Instance parameters prove an ancestor uses.
    std::map<std::string, std::vector<SourceSpan>> instanceParameters;
    Json assertions = Json::array(); // !compiler_assert, evaluated after allocation.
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
    bool incremental = false;
    Json previousPieces = Json::object(), parsedPieces = Json::object();
    Json previousEnvironments = Json::object(), parsedEnvironments = Json::object();
    std::map<std::string, std::string> previousSources;
    std::map<std::string, std::string> sources;
    Json importEdges = Json::array();
    std::set<std::string> observedTrees;
    std::map<std::string, size_t> smallTrees;
    size_t reusedPieces = 0, rebuiltPieces = 0;
    Module load(const std::string& file, const std::string& text);
};
std::string pointerKey(std::string s);
std::string nativeMember(const std::string& name);
Json spanJson(const SourceSpan& span);
SourceSpan getSpan(const Json& value);
std::vector<Token> lex(const std::string& file, const std::string& text, bool templateArguments = false);
void pack(Structure& structure);
void packFree(Structure& structure);
void lower(Context& context, Module& module);
void checkRequirements(Module& module);
struct PayloadTransportGroup {
    std::string ownerPath, groupPath, name;
};
void optimizePayloadTransport(Context& context, Module& module,
                              const std::vector<PayloadTransportGroup>& groups);
void collapsePayloadRelays(Context& context, Module& module,
                           const std::vector<PayloadTransportGroup>& groups);
void optimizeDecoderExpressions(Context& context, Module& module,
                                const std::vector<PayloadTransportGroup>& groups);
void placeDecoders(Context& context, Module& module,
                   const std::vector<PayloadTransportGroup>& groups);
void deduplicateControlTrees(Context& context, Module& module, const std::set<std::string>& ownedNames,
                             const std::vector<PayloadTransportGroup>& groups);
void emitLayouts(Context& context, const Module& module);
void fingerprint(Json& layout);
std::string controlPath(const std::string& pointer);
} // namespace jsonuic::detail
