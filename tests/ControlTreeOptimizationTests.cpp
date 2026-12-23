#include "../src/BindingOptimization.hpp"
#include "jsonuic/Compiler.hpp"
#include <iostream>
#include <stdexcept>
using namespace jsonuic;
namespace {
void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}
Result compile(const std::string& source, bool trees = true) {
    auto result = Compiler{}.compileText(
        "trees", "!language latest; !compiler optimize names disable; !compiler optimize trees " +
                     std::string(trees ? "enable; " : "disable; ") + source);
    if (!result.ok())
        throw std::runtime_error(result.diagnostics.front().message);
    return result;
}
Json fixture(size_t count = 12) {
    Json controls = Json::array();
    for (size_t i = 0; i < count; ++i) {
        Json bindings = Json::array();
        for (int n = 0; n < 6; ++n)
            bindings.push_back({{"binding_type", "view"},
                                {"source_control_name", "data"},
                                {"source_property_name",
                                 "(#value * " + std::to_string(i + 1) + " + " + std::to_string(n) + ")"},
                                {"target_property_name", "#computed_" + std::to_string(n)},
                                {"resolve_ancestor_scope", true}});
        controls.push_back({{"cell_" + std::to_string(i),
                             {{"type", "panel"},
                              {"grid_position", Json::array({i % 4, i / 4})},
                              {"collection_index", i},
                              {"size", Json::array({24, 24})},
                              {"alpha", 1.0},
                              {"bindings", bindings},
                              {"controls", Json::array({{{"icon_" + std::to_string(i) + "@common.icon",
                                                          {{"type", "image"},
                                                           {"texture", "textures/ui/test"},
                                                           {"size", Json::array({16, 16})}}}}})}}}});
    }
    return {{"namespace", "test"}, {"root", {{"type", "panel"}, {"controls", controls}}}};
}
size_t bases(const Result& result) {
    return result.optimizationStatistics["control_trees"]["shared_bases"].get<size_t>();
}
void validMappings(const Result& result) {
    for (const auto& mapping : result.mappings)
        require(result.document.contains(Json::json_pointer(mapping.pointer)),
                "Mapped source pointer exists after factoring: " + mapping.pointer);
}
} // namespace
int main() {
    try {
        auto document = fixture();
        const auto optimized = compile(document.dump()), baseline = compile(document.dump(), false);
        require(bases(optimized) == 1 &&
                    optimized.optimizationStatistics["control_trees"]["factored_instances"] == 12,
                "Sibling trees share one parameterized definition");
        require(optimized.document.dump().size() < baseline.document.dump().size(), "Factoring saves bytes");
        require(optimized.optimizationStatistics["control_trees"]["saved_bytes"] ==
                    baseline.document.dump().size() - optimized.document.dump().size(),
                "Saved bytes match the complete compact documents");
        const auto& shared = optimized.document["__jx_tree_0"];
        require(shared["alpha"].is_number_float() && shared["alpha"] == 1.0,
                "Native float constants retain their JSON type");
        require(shared["grid_position"].is_string(),
                "Native raw-axis arrays parameterize the whole property, never their entries");
        require(shared["bindings"].size() == 6, "No runtime helper bindings are introduced");
        require(shared["controls"][0].begin().key().starts_with('$'), "Child names use native parameters");
        for (size_t i = 0; i < 12; ++i) {
            const auto& entry = optimized.document["root"]["controls"][i];
            require(entry.begin().key() == "cell_" + std::to_string(i) + "@test.__jx_tree_0",
                    "Bare instance names and order remain stable");
            require(!entry.begin().value().contains("variables"),
                    "Instance parameters use ordinary native variables, not conditional assignment blocks");
            size_t expressions = 0;
            for (const auto& [name, value] : entry.begin().value().items()) {
                require(shared.contains(name + "|default"),
                        "Every generated parameter is declared in the shared base");
                expressions += value.is_string() && value.get_ref<const std::string&>().starts_with('(');
            }
            require(expressions == 0,
                    "Matching expression trees parameterize leaves instead of whole strings");
        }
        require(optimized.statistics()["bindings"] == 6 && baseline.statistics()["bindings"] == 72,
                "Statistics count declarations, without counting inherited runtime copies");
        validMappings(optimized);
        require(compile(document.dump()).document == optimized.document, "Factoring is deterministic");
        auto compactFixture = fixture();
        compactFixture["root"]["$t00|default"] = 123;
        const auto compactTree = compile("!compiler optimize names enable; " + compactFixture.dump());
        require(compactTree.document["root"]["$t00|default"] == 123 &&
                    compactTree.document.dump().find("$__jx_tree_0_p") == std::string::npos,
                "Generated parameters compact without colliding with authored defaults");
        validMappings(compactTree);
        auto offsets = fixture();
        for (size_t i = 0; i < 12; ++i)
            offsets["root"]["controls"][i].begin().value()["layer"] = i + 21;
        const auto derived = compile(offsets.dump());
        require(derived.optimizationStatistics["control_trees"]["derived_parameters"].get<size_t>() > 0,
                "Proven integer offsets eliminate redundant instance parameters");
        validMappings(derived);
        for (size_t i = 0; i < 12; ++i)
            offsets["root"]["controls"][i].begin().value()["layer"] = double(i) + 21.0;
        const auto floats = compile(offsets.dump());
        require(floats.optimizationStatistics["control_trees"]["derived_parameters"] <
                    derived.optimizationStatistics["control_trees"]["derived_parameters"],
                "Float columns are never treated as exact integer offsets");
        document["root"]["$__jx_tree_0_p0"] = 77;
        require(compile(document.dump()).document["__jx_tree_0"].dump().find("$__jx_tree_0_p0\"") ==
                    std::string::npos,
                "Authored parameter names cannot collide with generated holes");
        document = fixture();
        document["__jx_tree_0@common.panel"] = {{"type", "panel"}};
        const auto collision = compile(document.dump());
        require(collision.document.contains("__jx_tree_1") && !collision.document.contains("__jx_tree_0"),
                "Inherited authored definitions reserve their bare name too");
        document = fixture();
        for (auto& entry : document["root"]["controls"])
            entry.begin().value()["variables"] = {{"$existing", 1}};
        require(bases(compile(document.dump())) == 0,
                "Existing conditional parameter blocks keep their scope");
        document = fixture();
        for (auto& entry : document["root"]["controls"])
            entry.begin().value()["modifications"] = Json::array();
        require(bases(compile(document.dump())) == 0, "Native modifications are not factored");
        document = fixture();
        for (size_t i = 0; i < 12; ++i)
            document["root"]["controls"][i].begin().value()["texture"] = "$alias_" + std::to_string(i);
        require(bases(compile(document.dump())) == 0,
                "Varying construction aliases keep their original scope");
        document = fixture();
        for (auto& entry : document["root"]["controls"])
            entry.begin().value()["bindings"][0]["target_property_name"] = "#jx_payload";
        require(bases(compile(document.dump())) == 0, "Physical payload readers remain independent");
        const auto templates = compile(R"jx(
            {"namespace":"test", !template<Integer I> "cell": {
                "type":"panel", "$index":I, "size":[24,24], "collection_index":I,
                "anchor_from":"top_left","anchor_to":"top_left","offset":[0,0],
                "controls":[{"icon":{"type":"image","texture":"textures/ui/test","size":[16,16]}},
                    {"label":{"type":"label","text":"a long label for a sufficiently substantial control",
                        "color":[1,1,1],"shadow":true,"size":[100,24]}}]},
             "root":{"controls":[!for i in range(12) {"cell_<i>@cell<i>":{}}]}}
        )jx");
        require(bases(templates) == 1 && templates.document["root"]["controls"].size() == 12,
                "Template specializations share a body while retaining their public aliases");
        validMappings(templates);
        require(templates.statistics()["template_specializations"] == 0 &&
                    templates.optimizationStatistics["control_trees"]["inlined_specializations"] == 12,
                "Single-use internal aliases are inlined before factoring");
        const auto escaping = compile(R"jx({"namespace":"test",
            !template<Integer I> "cell":{"type":"panel","$index":I},
            "root":{"controls":[{"first@cell<0>":{}},{"second@cell<0>":{}}]}})jx");
        require(escaping.statistics()["template_specializations"] == 1,
                "Multiply used specializations retain one definition");
        const auto nestedTemplates = compile(R"jx({"namespace":"test",
            !template<Integer I> "inner":{"type":"label","text":I},
            !template<Integer I> "outer":{"type":"panel","controls":[{"leaf@inner<I>":{}}]},
            "root":{"controls":[{"first@outer<0>":{}},{"second@outer<1>":{}}]}})jx");
        require(nestedTemplates.statistics()["template_specializations"] == 0 &&
                    nestedTemplates.optimizationStatistics["control_trees"]["inlined_specializations"] == 4,
                "Reference index follows single-use templates as enclosing bodies move");
        require(
            nestedTemplates.document["root"]["controls"][0]["first"]["controls"][0]["leaf"]["text"] == 0 &&
                nestedTemplates.document["root"]["controls"][1]["second"]["controls"][0]["leaf"]["text"] == 1,
            "Nested inlining preserves instance-specific values");
        validMappings(nestedTemplates);
        const auto sharedInner = compile(R"jx({"namespace":"test",
            !template<Integer I> "inner":{"type":"label","text":I},
            !template<Integer I> "outer":{"type":"panel","controls":[{"leaf@inner<0>":{}}]},
            "root":{"controls":[{"first@outer<0>":{}},{"second@outer<1>":{}}]}})jx");
        require(sharedInner.statistics()["template_specializations"] == 1,
                "Moving two enclosing definitions preserves a multiply used inner template");
        validMappings(sharedInner);
        const auto literals = compile(R"jx(
            !structure Data { Value: Radix<16>; }
            {"namespace":"test","root":{"controls":[!packgroup Bus [!use in range(12) Data as Records[]];
              !for i in range(12) {"cell_<i>":{"type":"panel","size":[24,24],
                "alpha":!expr(!ref(Records[i].Value) * 1.0 / 64),
                "controls":[{"nested":{"type":"image","size":[16,16],
                    "alpha":!expr(!ref(Records[i].Value) * 2.0 / 32),
                    "texture":"textures/ui/test","anchor_from":"center","anchor_to":"center"}}]}}]}}
        )jx");
        require(bases(literals) > 0, "Literal scope regression exercises factoring");
        size_t checks = 0;
        std::function<void(const Json&)> construction = [&](const Json& value) {
            if (value.is_object()) {
                std::map<std::string, Json> ordered;
                for (const auto& [key, child] : value.items())
                    if (key.starts_with('$'))
                        ordered[key] = child;
                std::set<std::string> available;
                for (const auto& [key, argument] : ordered) {
                    if (argument.is_string())
                        jsonuic::detail::rewriteNativeTokens(
                            argument.get<std::string>(), [&](const std::string& token) {
                                if (token.starts_with("$__jx_0_literal_")) {
                                    ++checks;
                                    require(available.contains(token),
                                            "Literal must exist before expression construction, without "
                                            "inherited locals");
                                }
                                return token;
                            });
                    available.insert(key.ends_with("|default") ? key.substr(0, key.size() - 8) : key);
                }
                for (const auto& child : value)
                    construction(child);
            } else if (value.is_array())
                for (const auto& child : value)
                    construction(child);
        };
        construction(literals.document);
        require(checks == 0,
                "AST leaf parameters avoid relocating expressions that depend on inherited literals");
        size_t literalReferences = 0;
        std::function<void(const Json&)> countLiteralReferences = [&](const Json& node) {
            if (node.is_object())
                for (const auto& [key, value] : node.items()) {
                    if (key == "source_property_name" && value.is_string() &&
                        value.get<std::string>().find("$__jx_0_literal_") != std::string::npos)
                        ++literalReferences;
                    countLiteralReferences(value);
                }
            else if (node.is_array())
                for (const auto& value : node)
                    countLiteralReferences(value);
        };
        countLiteralReferences(literals.document);
        require(literalReferences >= 2,
                "Shared expressions retain outer and nested typed literal references");
        const std::string packed = R"jx(!structure Data { Value: Radix<256>; Slot: ItemSlot; }
            {"namespace":"test","root":{"controls":[!packgroup Bus [!use in range(12) Data as Records[]];]}}
            !emitlayout(root) to "layout.json";)jx";
        const auto packedOn = compile(packed), packedOff = compile(packed, false);
        require(packedOn.layout == packedOff.layout &&
                    packedOn.artifacts[0].content == packedOff.artifacts[0].content,
                "Reader sharing preserves allocation and emitted layout bytes");
        const auto& oldReaders = packedOff.document["root"]["controls"][0]["Bus"]["controls"];
        const auto& sharedReaders = packedOn.document["root"]["controls"][0]["Bus"]["controls"];
        require(sharedReaders.size() == oldReaders.size() && sharedReaders.size() == 3,
                "All physical reader instances remain present");
        std::set<std::string> readerBases;
        for (size_t i = 0; i < sharedReaders.size(); ++i) {
            const auto& entry = sharedReaders[i];
            const auto key = entry.begin().key();
            const auto at = key.find('@');
            require(at != std::string::npos && key.substr(0, at) == oldReaders[i].begin().key(),
                    "Reader instance name stays stable for source_control_name lookup");
            const auto base = key.substr(at + 1 + std::string("test.").size());
            readerBases.insert(base);
            auto resolved = packedOn.document.at(base);
            const auto parameter = resolved.at("collection_index").get<std::string>();
            require(resolved.contains(parameter + "|default"), "Reader index declares a native default");
            resolved["collection_index"] = entry.begin().value().at(parameter);
            resolved.erase(parameter + "|default");
            require(resolved.dump() == oldReaders[i].begin().value().dump(),
                    "Expanded reader preserves exact bindings, channel conditions, float defaults and index");
        }
        require(readerBases.size() == 1 && packedOn.document.dump().size() < packedOff.document.dump().size(),
                "Identical physical readers share one smaller declaration");
        require(packedOn.document["root"]["bindings"] == packedOff.document["root"]["bindings"],
                "Owner relays still address independent reader instances");
        require(compile(packed).document == packedOn.document, "Reader sharing is deterministic");
        const auto differentChannels = compile(R"jx(
            !structure A { V: Radix<2147483648>; } !transport(ItemSlot, "first_items");
            !structure B { V: Radix<2147483648>; } !transport(ItemSlot, "second_items");
            {"root":{"controls":[!packgroup First [!use A as A1];
                                  !packgroup Second [!use B as B1];]}}
        )jx");
        require(bases(differentChannels) == 0, "Readers with different collection contracts cannot share");

        std::vector<std::string> stages;
        Options options;
        options.onStage = [&](const std::string& stage) { stages.push_back(stage); };
        require(Compiler(options).compileText("stages", "!language latest; {}").ok(), "Observer compiles");
        require(stages ==
                    std::vector<std::string>{
                        "Parse and allocate", "Lower transport and bindings",
                        "Analyze and simplify generated expressions",
                        "Optimize bindings: CSE, fusion and hoisting",
                        "Simplify expressions after binding optimization",
                        "Optimize payload transport: relay whole slots", "Share decoder subexpressions",
                        "Collapse payload relay hops", "Place decoders near consumers",
                        "Optimize control trees: anti-unification", "Compact internal binding names",
                        "Finalize document and layout", "Emit layouts"},
                "Host progress reports real passes in order");
        std::cout << "Tree anti-unification, declared parameters, statistics and stable layout passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
