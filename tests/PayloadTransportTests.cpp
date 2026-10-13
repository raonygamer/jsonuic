#include "BedrockJsonUI/Compiler.hpp"
#include <iostream>
#include <stdexcept>
using namespace bedrock::jsonui;
namespace {
void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}
Result compile(const std::string& body, bool optimize) {
    auto result =
        Compiler{}.compileText("payloads", "!language latest; !compiler optimize names disable; !compiler optimize trees disable; !compiler "
                                           "optimize decoders disable; !compiler optimize relays disable; "
                                           "!compiler optimize payloads " +
                                               std::string(optimize ? "enable; " : "disable; ") + body);
    require(result.ok(), result.ok() ? "" : result.diagnostics.front().message);
    return result;
}
const Json& group(const Result& result, size_t i) {
    return result.document["root"]["controls"][i].begin().value();
}
} // namespace
int main() {
    try {
        const std::string fixture = R"jx(
            !structure Data { Kind: Radix<3>; Value: Radix<7>; Active: Boolean; Slot: ItemSlot; }
            {"namespace":"test", "root":{"type":"panel", "property_bag":{"#jx_transport_payload_0":77,"#j0":99},
                "controls":[!packgroup First [!use in range(3) Data as Entries[]];
                            !packgroup Second [!use Data as Extra];
                    {"text":{"text":!expr(!ref(Entries[1].Value) + !ref(Extra.Value))}}]}}
            !emitlayout(root) to "layout.json";
        )jx";
        const auto defaults = Compiler{}.compileText("defaults", "!language latest; " + fixture);
        const auto maximum = Compiler{}.compileText("defaults", "!language latest; !compiler optimize max; " + fixture);
        require(defaults.ok() && maximum.ok() && defaults.document == maximum.document &&
                    defaults.layout == maximum.layout &&
                    defaults.optimizationStatistics["names"]["renamed"].get<size_t>() > 0,
                "Default optimization equals max, including private name compaction");
        const auto optimized = compile(fixture, true), baseline = compile(fixture, false);
        const auto& stats = optimized.optimizationStatistics["payload_transport"];
        require(stats["moved_decoders"] == 12 && stats["relayed_slots"] == 2 &&
                    stats["removed_bindings"] == 20,
                "Whole-slot transport replaces per-field relay pairs");
        require(optimized.statistics()["bindings"].get<size_t>() + 20 == baseline.statistics()["bindings"],
                "Reported reduction matches emitted binding count");
        require(optimized.layout == baseline.layout &&
                    optimized.artifacts[0].content == baseline.artifacts[0].content,
                "Physical allocation and all emitted layout bytes remain stable");
        require(optimized.document["root"]["property_bag"]["#jx_transport_payload_0"] == 77,
                "Generated payload property does not collide with authored storage");
        for (size_t g = 0; g < 2; ++g) {
            const auto& oldReaders = group(baseline, g)["controls"];
            const auto& newReaders = group(optimized, g)["controls"];
            require(oldReaders.size() == newReaders.size(), "No helper controls are added");
            for (size_t i = 0; i < newReaders.size(); ++i) {
                const auto& reader = newReaders[i].begin().value();
                const auto& old = oldReaders[i].begin().value();
                require(reader["bindings"].size() == 7,
                        "Reader contains only native channels and payload reconstruction");
                for (size_t b = 0; b < 7; ++b)
                    require(reader["bindings"][b] == old["bindings"][b],
                            "Channels and payload math stay byte-identical");
                require(reader["property_bag"] == old["property_bag"] &&
                            reader["collection_index"] == old["collection_index"],
                        "Reader index and types are unchanged");
            }
        }
        for (const auto& mapping : optimized.mappings) {
            if (!optimized.document.contains(Json::json_pointer(mapping.pointer))) {
                bool preexisting = false;
                for (const auto& original : baseline.mappings)
                    if (original.pointer == mapping.pointer &&
                        !baseline.document.contains(Json::json_pointer(original.pointer)))
                        preexisting = true;
                if (preexisting)
                    continue;
            }
            require(optimized.document.contains(Json::json_pointer(mapping.pointer)),
                    "Source mapping resolves after moving field decoder: " + mapping.pointer);
            if (!mapping.member.empty() && mapping.pointer.find("bindings/") != std::string::npos)
                require(mapping.pointer.starts_with("/root/bindings/"),
                        "Raw field source follows its decoder to owner");
        }
        require(compile(fixture, true).document == optimized.document, "Transport output is deterministic");
        const auto compact = compile("!compiler optimize names enable; " + fixture, true);
        require(compact.layout == optimized.layout &&
                    compact.artifacts[0].content == optimized.artifacts[0].content,
                "Name compaction preserves public layout and artifact bytes");
        require(compact.document["root"]["property_bag"]["#j0"] == 99,
                "Compact identifiers avoid authored property collisions");
        require(compact.optimizationStatistics["names"]["renamed"].get<size_t>() > 0 &&
                    compact.document.dump().size() < optimized.document.dump().size(),
                "Only proven private properties are compacted");
        require(compact.mappings.size() == optimized.mappings.size(),
                "Name compaction retains source mappings");
        for (size_t i = 0; i < compact.mappings.size(); ++i)
            if (optimized.document.contains(Json::json_pointer(optimized.mappings[i].pointer)))
                require(compact.document.contains(Json::json_pointer(compact.mappings[i].pointer)),
                        "Compacted source mappings resolve: " + compact.mappings[i].pointer);
        const auto direct = compile("!compiler optimize relays enable; " + fixture, true);
        require(direct.optimizationStatistics["relays"]["removed_bindings"] == 2,
                "Direct owner imports remove one relay per payload");
        require(!group(direct, 0).contains("bindings") && !group(direct, 1).contains("bindings"),
                "Collection groups retain their readers without relay bindings");
        require(direct.layout == optimized.layout, "Direct imports preserve all runtime control paths");
        size_t directImports = 0;
        for (const auto& binding : direct.document["root"]["bindings"])
            directImports += binding.value("source_property_name", "") == "#jx_payload";
        require(directImports == 2, "Owner imports every reader payload directly");
        const std::string escaped = R"jx(
            !structure Data { A: Radix<3>; B: Radix<7>; }
            {"root":{"controls":[!packgroup Bus [!use Data as D];
                {"external":{"bindings":[{"binding_type":"view","source_control_name":"Bus",
                    "source_property_name":"#private", "target_property_name":"#value"}]}}]}}
        )jx";
        require(compile(escaped, true).document == compile(escaped, false).document,
                "Authored consumers of intermediate controls prevent relocation");
        std::cout << "Payload relay collapse, collisions, source mappings, escape fallback and stable "
                     "layouts passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
