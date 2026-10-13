#include "../src/BindingOptimization.hpp"
#include <iostream>
#include <stdexcept>
using namespace bedrock::jsonui;
using namespace bedrock::jsonui::detail;
void require(bool b, const char* message) {
    if (!b)
        throw std::runtime_error(message);
}
int main() {
    try {
        const auto fixture = Json::parse(R"jx({
            "main":{"controls":[{"data":{"type":"panel",
                "property_bag":{"#field":0,"#single":0,"#word":0},
                "bindings":[
                    {"binding_type":"view","source_control_name":"reader","source_property_name":"#payload","target_property_name":"#word"},
                    {"binding_type":"view","source_property_name":"(#word / 3)","target_property_name":"#field"},
                    {"binding_type":"view","source_property_name":"(#word + 2)","target_property_name":"#single"}
                ],
                "controls":[
                    {"panel":{"type":"panel","controls":[
                        {"left":{"type":"label","bindings":[{"binding_type":"view","source_control_name":"data","source_property_name":"(#field > 0)","target_property_name":"#visible","resolve_ancestor_scope":true}]}},
                        {"right":{"type":"label","bindings":[{"binding_type":"view","source_control_name":"data","source_property_name":"#field","target_property_name":"#text","resolve_ancestor_scope":true}]}}
                    ]}},
                    {"single":{"type":"label","bindings":[{"binding_type":"view","source_control_name":"data","source_property_name":"(#single * 2)","target_property_name":"#text","resolve_ancestor_scope":true}]}}
                ]
            }}]}
        })jx");
        const auto run = [&](Json document) {
            Context context;
            Module module;
            module.document = std::move(document);
            module.privateProperties = {"#field", "#single", "#word"};
            context.result.mappings.push_back(
                {"/main/controls/0/data/bindings/1/source_property_name", {}, "", ""});
            context.result.mappings.push_back(
                {"/main/controls/0/data/bindings/2/source_property_name", {}, "", ""});
            context.result.mappings.push_back({"/main/controls/0/data/property_bag/#field", {}, "", ""});
            placeDecoders(context, module, {{"/main/controls/0/data", "", "Bus"}});
            for (const auto& mapping : context.result.mappings)
                require(module.document.contains(Json::json_pointer(mapping.pointer)),
                        "Decoder source mappings follow moved and fused computations");
            return std::make_pair(module.document, context.result.optimizationStatistics["placement"]);
        };
        const auto [document, stats] = run(fixture);
        const auto& owner = document["main"]["controls"][0]["data"];
        const auto& panel = owner["controls"][0]["panel"];
        const auto& single = owner["controls"][1]["single"]["bindings"][0];
        require(stats["moved_decoders"] == 1 && stats["fused_decoders"] == 1,
                "Sink shared field and fuse single use");
        require(owner["bindings"].size() == 1, "Keep physical payload import at original owner");
        require(panel["bindings"][0]["source_control_name"] == "data",
                "Decoder retains original upstream bag");
        require(panel["controls"][0]["left"]["bindings"][0]["source_control_name"] == "panel",
                "Consumer reads nearest common parent");
        require(single["source_property_name"] == "((#word + 2) * 2)" &&
                    single["source_control_name"] == "data",
                "Single consumer decodes directly with exact grouping");
        require(!owner["property_bag"].contains("#field") && panel["property_bag"]["#field"] == 0,
                "Initial storage follows moved decoder");
        auto inherited = fixture;
        inherited["shared"] = inherited["main"]["controls"][0]["data"]["controls"][0]["panel"];
        inherited["main"]["controls"][0]["data"]["controls"][0] = {{"panel@shared", Json::object()}};
        require(run(inherited).first["shared"].contains("bindings"),
                "Single empty local inheritance preserves a proven common ancestor");
        inherited["main"]["controls"][0]["data"]["controls"].push_back({{"second@shared", Json::object()}});
        require(!run(inherited).first["shared"].contains("bindings"),
                "Reused definition ancestry remains conservative");
        auto scheduled = fixture;
        scheduled["main"]["controls"][0]["data"]["controls"][1]["single"]["bindings"][0]
                 ["binding_condition"] = "once";
        require(run(scheduled).second["fused_decoders"] == 0,
                "Scheduled bindings retain their original decoder scope");
        auto escaped = fixture;
        escaped["main"]["controls"][0]["data"]["text"] = "#field";
        const auto [preserved, escapedStats] = run(escaped);
        require(escapedStats["moved_decoders"] == 0, "Owner property reads pin the decoder");
        auto opaque = fixture;
        opaque["main"]["controls"][0]["data"]["controls"][0]["panel"]["bindings"] = "$unknown";
        const auto [safe, safeStats] = run(opaque);
        require(safeStats["moved_decoders"] == 0 && safeStats["fused_decoders"] == 0,
                "Opaque binding arrays prevent relocation");
        auto mixed = fixture;
        mixed["main"]["controls"][0]["data"]["controls"][1]["single"]["bindings"][0]["source_property_name"] =
            "(#single + #unknown)";
        require(run(mixed).second["fused_decoders"] == 0, "Unknown input scope prevents local fusion");
        std::cout << "Nearest common consumer, direct decode, initial values and escape fallbacks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
