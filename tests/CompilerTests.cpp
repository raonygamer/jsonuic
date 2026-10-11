#include "BedrockJsonUI/Compiler.hpp"
#include <iostream>
#include <regex>
#include <functional>
#include <stdexcept>
using namespace bedrock::jsonui;
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
int main() {
    try {
        Compiler compiler;
        auto plain = compiler.compileText(
            "plain", R"jx(!language 5; {"namespace":"plain","x":{"value":1.0,"text":"!ref(a.b)"}})jx");
        require(plain.ok() && plain.document["x"]["value"].is_number_float(),
                "Plain JSON preserves float types");
        auto source =
            R"(!language 5; !structure Liquid { type: radix<0,15>; amount: radix<0,6075>; offset: radix<0,64>; click: ItemSlot; }
        {"namespace":"test", "main":{"type":"panel", "controls":[ !use Liquid as liquid at(15); {"fill":{"type":"image","clip_ratio":!expr(1.0 - (!ref(liquid.amount) / 6075))}} ]}})";
        auto result = compiler.compileText("test", source);
        if (!result.ok())
            throw std::runtime_error(result.diagnostics.front().message);
        require(result.layout["structures"]["Liquid"]["slot_count"] == 2, "Sequential radix packing");
        require(result.layout["instances"]["main/liquid"]["fields"]["click"]["index"] == 16,
                "Item slot offset");
        require(result.layout["structures"]["Liquid"]["fields"]["offset"]["multiplier"] == 97216,
                "Mixed radix multiplier");
        require(result.references.size() == 2 && !result.mappings.empty(), "Metadata");
        require(result.document.dump().find("__jx\"") == std::string::npos,
                "No compiler directives in output");

        auto aliases = compiler.compileText("aliases", R"jx(!language 5;
            !structure Data { item: ItemSlot; }
            {"namespace":"test","main":{"controls":[
                !packgroup data !alias("stable_group") !aggressive [
                    !use Data as header !alias("header"),
                    !use in range(2,6,2) Data as records[] !alias((I) -> "item_<I>"),
                    !use Data as plain
                ],
                !use Data as other !alias("standalone"),
                !use Data as unchanged
            ]}}
            !emitlayout(main/data/header) to "group.json";
            !emitlayout(other) to "single.json";
        )jx");
        if (!aliases.ok()) throw std::runtime_error(aliases.diagnostics.front().message);
        require(aliases.layout["aliases"] == Json({
            {"stable_group", "main/data"}, {"stable_group/header", "main/data/header"},
            {"stable_group/item_2", "main/data/records_2"}, {"stable_group/item_4", "main/data/records_4"},
            {"stable_group/plain", "main/data/plain"}, {"standalone", "main/other"}
        }), "Aliases preserve real paths and use the group alias as relative prefix");
        require(aliases.artifacts[0].content["aliases"].size() == 5 &&
                aliases.artifacts[1].content["aliases"] == Json({{"standalone", "main/other"}}),
                "Emitted aliases include whole selected groups and exclude unrelated paths");
        require(!result.layout.contains("aliases"), "Without aliases the existing manifest contract is unchanged");
        auto rangedAlias = compiler.compileText("standalone-range-alias", R"jx(!language 5;
            !const I = 9;
            !structure Data { item: ItemSlot; }
            {"root":{"controls":[!use in range(2) Data as items[] !alias((I) -> "slot_<I>"),
                !use Data as tail !alias("tail_<I>")]}}
        )jx");
        require(rangedAlias.ok() && rangedAlias.layout["aliases"]["slot_1"] == "root/items_1" &&
                rangedAlias.layout["aliases"]["tail_9"] == "root/tail", "Alias range parameters do not leak or overwrite constants");
        for (const auto& entries : {
            "!use D as a !alias(\"same\"), !use D as b !alias(\"same\")",
            "!use in range(2) D as items[] !alias((I) -> \"same\")",
            "!packgroup group !alias(\"group\") [!use D as a !alias(\"same\"), !use D as b !alias(\"same\")]",
            "!use D as a !alias(\"\")",
            "!use D as a !alias(\"a/b\")",
            "!use in range(0) D as empty[] !alias(\"invalid_range_form\")",
            "!packgroup group !alias(\"one\") !alias(\"two\") [!use D as a]"
        }) require(!compiler.compileText("invalid-alias", std::string("!language 5; !structure D { item: ItemSlot; } {\"root\":{\"controls\":[") + entries + "]}}").ok(),
                   "Reject duplicate, empty, malformed and incorrectly ranged aliases");

        auto metadata = compiler.compileText("slot-metadata", R"jx(!language 5;
            !structure Data { value: radix<0,15>; item: ItemSlot, collection("other_items"); }
            {"namespace":"slots","main":{"controls":[!use Data as data at(15),
                {"button":{"type":"button","collection_index":!indexof(!ref(data.item)),
                    "collection_name":!collectionof(!ref(data.item)),
                    "size":[!expr(!indexof(!ref(data.value)) + 2),18]}}
            ]}}
        )jx");
        if (!metadata.ok()) throw std::runtime_error(metadata.diagnostics.front().message);
        const auto& metadataButton = metadata.document["main"]["controls"][1]["button"];
        const auto& metadataFields = metadata.layout["instances"]["main/data"]["fields"];
        require(metadataButton["collection_index"] == metadataFields["item"]["index"] &&
                metadataButton["collection_name"] == "other_items", "Field metadata uses the actual index and field collection");
        require(metadataButton["size"][0] == metadataFields["value"]["index"].get<int>() + 2 &&
                !metadataButton.contains("bindings"), "Index metadata folds without runtime bindings, including radix fields");
        require(metadata.references.size() == 4, "Metadata references retain field navigation");
        auto groupedMetadata = compiler.compileText("group-metadata", R"jx(!language 5;
            !structure Data { value: radix<0,15>; item: ItemSlot; }
            {"namespace":"slots", !template<integer I> "button": {
                "type":"button", "collection_index":!indexof(!ref(records[I].item)),
                "collection_name":!collectionof(!ref(records[I].value))
            },"main":{"controls":[!packgroup data at(10) !aggressive [!use in range(3) Data as records[]],
                {"a@button<2>":{}}]}}
        )jx");
        require(groupedMetadata.ok(), "Metadata resolves indexed template references after group packing");
        bool foundMetadataButton = false;
        for (auto it = groupedMetadata.document.begin(); it != groupedMetadata.document.end(); ++it) {
            if (!it.value().is_object() || it.value().value("type", "") != "button") continue;
            foundMetadataButton = true;
            require(it.value()["collection_index"] == groupedMetadata.layout["instances"]["main/data/records_2"]["fields"]["item"]["index"] &&
                    it.value()["collection_name"] == "container_items", "Metadata uses final packed field allocation");
        }
        require(foundMetadataButton, "Specialized metadata button emitted");
        for (const auto& call : {"!indexof(!ref(data.missing))", "!collectionof(!ref(missing.item))",
                                "!indexof(!ref(data.item.present))", "!collectionof(1)", "!indexof(16)"}) {
            require(!compiler.compileText("invalid-metadata", std::string("!language 5; !structure D { item: ItemSlot; } ") +
                "{\"main\":{\"controls\":[!use D as data,{\"button\":{\"collection_index\":" + call + "}}]}}").ok(),
                "Metadata rejects invalid references, presence expressions and numeric arguments");
        }

        auto carrier = compiler.compileText("carrier", R"jx(!language 5;
            !structure Data { color: radix<0,16777215>; count: radix<0,63>; item: ItemSlot; } !carrier(30bit);
            {"namespace":"carrier","main":{"controls":[!use Data as data]}}
            !emitlayout(main/data) to "layout.json";
        )jx");
        if (!carrier.ok()) throw std::runtime_error(carrier.diagnostics.front().message);
        require(carrier.layout["structures"]["Data"]["slot_count"] == 2, "30 bits share one carrier plus the item slot");
        require(carrier.layout["instances"]["main/data"]["fields"]["count"]["multiplier"] == 16777216,
                "Count extends the RGB24 payload using an integer multiplier");
        require(carrier.layout["schema_version"] == 2 && carrier.artifacts[0].content["schema_version"] == 2,
                "Extended transport versions both the full and emitted contracts");
        require(carrier.layout["payload"]["count_min"] == 1 && carrier.layout["payload"]["count_max"] == 64 &&
                carrier.layout["payload"]["capacity"] == 1073741824, "Physical count excludes zero");
        require(carrier.document.dump().find("item_durability") == std::string::npos,
                "30-bit carriers need no durability bindings");
        require(!compiler.compileText("too-wide", "!language 5; !structure D { n: radix<0,1073741823>; }").ok(),
                "Large fields require an explicit 30-bit carrier");
        require(compiler.compileText("wide", "!language 5; !structure D { n: radix<0,1073741823>; } !carrier(30bit);").ok(),
                "A whole 30-bit field is allowed");
        require(!compiler.compileText("overflow", "!language 5; !structure D { n: radix<0,1073741824>; } !carrier(30bit);").ok(),
                "Carrier arithmetic never exceeds its 30-bit capacity");
        require(!compiler.compileText("unknown-carrier", "!language 5; !structure D { n: radix<0,1>; } !carrier(31bit);").ok(),
                "Unknown carrier widths produce diagnostics");
        require(!compiler.compileText("duplicate-carrier", "!language 5; !structure D { n: radix<0,1>; } !carrier(24bit) !carrier(30bit);").ok(),
                "Duplicate carrier modifiers produce diagnostics");
        require(!compiler.compileText("global-carrier", "!language 5; !structure D { n: radix<0,1>, scope(global); } !carrier(30bit);").ok(),
                "Stack-count carriers require a collection provider");
        auto carrierGroup = compiler.compileText("carrier-group", R"jx(!language 5;
            !structure D { n: radix<0,1023>; }
            {"namespace":"g","main":{"controls":[
                !packgroup data !pack_aggressive !carrier(30bit) [!use in range(3) D as records[]]
            ]}}
        )jx");
        require(carrierGroup.ok() && carrierGroup.layout["pack_groups"]["main/data"]["data_slot_count"] == 1,
                "Free-order packing uses all 30 bits across instances");
        require(carrierGroup.layout["instances"]["main/data/records_2"]["fields"]["n"]["channel"] == "color_count",
                "Group channel assignments override the standalone structure layout");
        for (const auto& modifier : {"", "!carrier(24bit)", "!carrier(30bit)"}) {
            auto inheritedCarrier = compiler.compileText("inherited-carrier", std::string(R"jx(!language 5;
                !structure D { n: radix<0,1023>; } !carrier(30bit);
                {"namespace":"g","main":{"controls":[!packgroup data )jx") + modifier + R"jx( !pack_aggressive [
                    !use in range(3) D as records[]
                ]]}})jx");
            if (!inheritedCarrier.ok()) throw std::runtime_error(inheritedCarrier.diagnostics.front().message);
            const bool legacy = std::string(modifier) == "!carrier(24bit)";
            require(inheritedCarrier.layout["pack_groups"]["main/data"]["data_slot_count"] == (legacy ? 2 : 1),
                    "Group inherits a 30-bit member unless its carrier is explicitly overridden");
            const auto& field = inheritedCarrier.layout["instances"]["main/data/records_0"]["fields"]["n"];
            require(field.value("channel", "color") == (legacy ? "color" : "color_count"),
                    "Inherited and overridden carrier match the emitted instance channel");
        }
        auto explicitLegacy = compiler.compileText("legacy", "!language 5; !structure D { n: radix<0,1>; } !carrier(24bit);");
        require(explicitLegacy.ok() && explicitLegacy.layout["schema_version"] == 1,
                "Explicit and default 24-bit carriers keep the existing manifest contract");
        const std::string packingFixture = R"jx(!language 5;
            !structure D {
                a: radix<0,4095>; b: radix<0,4095>; item: ItemSlot;
                c: radix<0,262143>; d: radix<0,262143>;
            } !carrier(30bit);
            {"namespace":"packing","main":{"controls":[!packgroup data )jx";
        const auto opportunistic = compiler.compileText("packing", packingFixture + "[!use D as record]]}}");
        require(opportunistic.ok(), "Pack groups need no packing modifier");
        const auto& ordinaryGroup = opportunistic.layout["pack_groups"]["main/data"];
        require(ordinaryGroup["packing"] == "opportunistic" && ordinaryGroup["data_slot_count"] == 3,
                "Default group preserves radix declaration order rather than reordering to save a slot");
        const auto& ordinaryFields = opportunistic.layout["instances"]["main/data/record"]["fields"];
        require(ordinaryFields["a"]["index"] == 0 && ordinaryFields["b"]["index"] == 0 &&
                ordinaryFields["b"]["multiplier"] == 4096 && ordinaryFields["c"]["index"] == 1 &&
                ordinaryFields["d"]["index"] == 2 && ordinaryFields["item"]["index"] == 3,
                "Opportunistic groups fill existing carriers first and allocate item slots after data");
        const auto reordered = compiler.compileText("packing", packingFixture + "!aggressive [!use D as record]]}}");
        const auto legacyReordered = compiler.compileText("packing", packingFixture + "!pack_aggressive [!use D as record]]}}");
        require(reordered.ok() && legacyReordered.ok() && reordered.document == legacyReordered.document &&
                reordered.layout == legacyReordered.layout &&
                reordered.layout["pack_groups"]["main/data"]["data_slot_count"] == 2,
                "Both aggressive spellings reorder fields into the same smaller layout");
        require(!compiler.compileText("packing", packingFixture + "!aggressive !pack_aggressive [!use D as record]]}}").ok(),
                "Combining aliases is a duplicate modifier");

        const auto templateSource = R"jx(!language 5;
        !structure Liquid { type: radix<0,15>; }
        {"namespace":"templated",
          !template<integer GeneratorIndex>
          "base":{"type":"image","$index":GeneratorIndex,
                  "visible":!ref(liquids[GeneratorIndex].type)},
          !template<integer Index>
          "derived@base<Index>":{"alpha":0.5},
          !template<>
          "empty":{"type":"panel"},
          "main":{"type":"panel","controls":[
            !packgroup data !pack_aggressive [ !use in range(2) Liquid as liquids[] ];
            !for i in range(2) {"control_<i>@derived<i>":{}},
            {"same@derived<0>":{}},
            {"zero@empty<>":{}}
          ]}
        })jx";
        auto templated = compiler.compileText("templates", templateSource);
        if (!templated.ok()) throw std::runtime_error(templated.diagnostics.front().message);
        require(templated.document.dump().find("!template") == std::string::npos,
                "Templates are compile-time declarations");
        const auto& controls = templated.document["main"]["controls"];
        require(controls.size() == 5 && controls[1].begin().key().starts_with("control_0@derived__jx_template_"),
                "Only base after @ is specialized; authored control name is preserved");
        require(controls[1].begin().key().substr(controls[1].begin().key().find('@')) ==
                controls[3].begin().key().substr(controls[3].begin().key().find('@')),
                "Identical template arguments reuse a specialization");
        require(templated.layout["instances"].contains("main/data/liquids_0") &&
                templated.layout["instances"].contains("main/data/liquids_1"),
                "Indexed use emits existing compatible logical instance names");
        int bases = 0;
        for (auto it = templated.document.begin(); it != templated.document.end(); ++it)
            if (it.key().starts_with("base__jx_template_")) {
                require(it.value()["$index"] == bases, "Nested template parameters are propagated");
                require(it.value().contains("bindings"), "Indexed references lower into native bindings");
                ++bases;
            }
        require(bases == 2, "Each distinct argument produces one specialized base");
        auto forwardTemplate = compiler.compileText("forward-template", R"jx(!language 5; {"namespace":"t",
            "main":{"controls":[{"control@base<3>":{}}]},
            !template<integer Index> "base":{"type":"panel","$index":Index}})jx");
        require(forwardTemplate.ok(), "Template declarations support forward references");
        require(!compiler.compileText("arity", R"jx(!language 5; {"namespace":"t",
            !template<integer I> "base":{},"main":{"controls":[{"c@base<>":{}}]}})jx").ok(),
                "Template arity mismatches are rejected");
        require(!compiler.compileText("typed", R"jx(!language 5; {"namespace":"t",
            !template<integer I> "base":{},"main":{"controls":[{"c@base<1.5>":{}}]}})jx").ok(),
                "Integer template parameters reject fractional arguments");
        require(!compiler.compileText("recursive", R"jx(!language 5; {"namespace":"t",
            !template<integer I> "base":{"controls":[{"c@base<I>":{}}]},
            "main":{"controls":[{"c@base<0>":{}}]}})jx").ok(), "Recursive specialization is bounded");
        auto ranged = compiler.compileText("ranged-use", R"jx(!language 5; !structure S { value: radix<0,3>; }
            {"namespace":"t","main":{"controls":[!use in range(2,6,2) S as slots[] at(10);
                {"read":{"alpha":!ref(slots[4].value)}},
                !use in range(0) S as empty[]]}})jx");
        require(ranged.ok() && ranged.layout["instances"]["main/slots_2"]["start_index"] == 10 &&
                ranged.layout["instances"]["main/slots_4"]["start_index"] == 11,
                "Ranged use supports stepped indices, explicit allocation and empty ranges");
        require(!compiler.compileText("duplicate-array", R"jx(!language 5; !structure S { value: radix<0,3>; }
            {"namespace":"t","main":{"controls":[!use in range(1) S as slots[]; !use S as slots_0]}})jx").ok(),
                "Indexed arrays cannot silently collide with existing logical instance names");
        for (const auto* options : {"max", "disable"}) {
            const auto dynamic = compiler.compileText("dynamic", std::string("!language 5; !compiler optimize ") + options + R"jx(
                !structure S { value: radix<0,100>; item: ItemSlot; }
                !const LIMIT = 6;
                {"namespace":"dynamic","main":{"type":"panel","controls":[
                    !packgroup data [!use in range(2,6,2) S as records[]],
                    {"consumer":{"property_bag":{"#selected":3,
                        "#value":!ref(records[!expandrange(this.property.selected - 1, 0, LIMIT)].value)},
                        "alpha":!expr(!ref(records[!ref(this.property.selected) - 1].value) + 1)}}
                ]}}
            )jx");
            require(dynamic.ok(), "Runtime indices and compiled ranges compile in both optimization modes");
            const auto& consumer = dynamic.document["main"]["controls"][1]["consumer"];
            size_t choices = 0;
            for (const auto& binding : consumer["bindings"])
                if (binding["target_property_name"].get<std::string>().starts_with("#jx_choice_")) ++choices;
            require(choices == 4, "Two references emit only the two declared sparse records each");
            require(dynamic.document.dump().find("expandrange") == std::string::npos,
                    "Runtime selectors lower entirely to native bindings");
            require(dynamic.layout["instances"].size() == 2, "Runtime references never allocate new slots");
        }
        const std::string indexedFixture = R"jx(!language 5; !structure S { value: radix<0,100>; item: ItemSlot; }
            {"main":{"controls":[!use in range(4) S as records[],
            {"consumer":{"property_bag":{"#selected":2},"alpha":)jx";
        const auto bounded = compiler.compileText("bounded", indexedFixture +
            "!ref(records[!expandrange(this.property.selected, 1, 3)].value)}}]}}");
        require(bounded.ok(), "Explicit compiled range bounds compile");
        size_t branches = 0;
        for (const auto& binding : bounded.document["main"]["controls"][4]["consumer"]["bindings"])
            if (binding["target_property_name"].get<std::string>().starts_with("#jx_choice_")) ++branches;
        require(branches == 2, "Explicit upper bound is exclusive and limits generated readers");
        const auto constant = compiler.compileText("constant-index", indexedFixture + "!ref(records[1 + 1].value)}}]}}");
        require(constant.ok(), "Constant index arithmetic stays a single static reference");
        const auto missingIndex = compiler.compileText("missing-index", indexedFixture +
            "!ref(records[!expandrange(0, 1, 3)].value)}}]}}");
        require(missingIndex.ok() && missingIndex.document["main"]["controls"][4]["consumer"]["property_bag"]["#alpha"] == 0,
                "Compile-time indices outside an explicit range return zero");
        const auto empty = compiler.compileText("empty-selector", R"jx(!language 5; !structure S { value: radix<0,100>; }
            {"main":{"controls":[!use in range(0) S as records[],
            {"consumer":{"alpha":!ref(records[this.property.selected].value)}}]}})jx");
        require(empty.ok() && empty.document["main"]["controls"][0]["consumer"]["property_bag"]["#alpha"] == 0,
                "A declared empty array safely returns zero");
        for (const auto* invalid : {
            "!ref(records[this.property.selected].item)",
            "!indexof(!ref(records[this.property.selected].value))",
            "!collectionof(!ref(records[this.property.selected].value))",
            "!ref(missing[this.property.selected].value)",
            "!ref(records[!expandrange(this.property.selected, 3, 1)].value)",
            "!ref(records[!expandrange(this.property.selected, -1, 3)].value)"})
            require(!compiler.compileText("bad-index", indexedFixture + invalid + "}}]}}").ok(),
                    "Invalid ranges, unknown arrays and runtime physical slot metadata are rejected");

        // Native UIEval loses adjacent closing groups; check the entire generated
        // decoder, including radix remainders and consumer expressions.
        std::function<void(const nlohmann::ordered_json&)> checkGroups = [&](const nlohmann::ordered_json& node) {
            if (node.is_object() && node.value("binding_type", "") == "view") {
                auto expression = node.at("source_property_name").get<std::string>();
                require(!std::regex_search(expression, std::regex(R"(\)\s*\))")),
                        "Generated expressions separate closing groups for native UIEval");
            }
            if (node.is_structured()) for (const auto& child : node) checkGroups(child);
        };
        checkGroups(result.document);
        auto aggressive = compiler.compileText(
            "a", "!language 5; !structure A { a: radix<0,15>; item: ItemSlot; b: radix<0,63>; } !pack_aggressive;");
        require(aggressive.ok() && aggressive.layout["structures"]["A"]["slot_count"] == 2,
                "Aggressive packing");
        const auto shortAggressive = compiler.compileText(
            "a", "!language 5; !structure A { a: radix<0,15>; item: ItemSlot; b: radix<0,63>; } !aggressive;");
        require(shortAggressive.ok() && shortAggressive.layout == aggressive.layout,
                "Aggressive alias also preserves standalone structure semantics");
        auto sequential =
            compiler.compileText("a", "!language 5; !structure A { a: radix<0,15>; item: ItemSlot; b: radix<0,63>; }");
        require(sequential.ok() && sequential.layout["structures"]["A"]["slot_count"] == 3,
                "Item breaks sequential packing");
        auto bad = compiler.compileText("bad", "!language 5; \n!structure A { a: radix<5,2>; }");
        require(!bad.ok() && bad.diagnostics[0].source.begin > 1, "Located diagnostic");
        Options options;
        options.resolveImport = [](const std::string&, const std::string& specifier) {
            return Source{specifier, "!language 5; !export structure Shared { n: radix<0,3>; }"};
        };
        auto imported = Compiler(options).compileText(
            "entry", "!language 5; !import { Shared } from \"@shared/data.jsonui\"; "
                     "{\"namespace\":\"x\",\"main\":{\"controls\":[!use Shared as data;]}}");
        require(imported.ok() && imported.dependencies.size() == 2, "Host-resolved imports");
        auto offsets = compiler.compileText("offsets", R"jx(!language 5;
            !structure A { value: radix<0,15>; item: ItemSlot; }
            {"namespace":"x","main":{"controls":[
                !use A as first at(15);
                !use A as second at(!offsetof<first> + !sizeof<A> * 2);
            ]}}
        )jx");
        require(offsets.ok() && offsets.layout["instances"]["main/second"]["start_index"] == 19,
                "sizeof/offsetof allocation arithmetic");
        auto loops = compiler.compileText("loops", R"jx(!language 5;
            !structure A { value: radix<0,15>; item: ItemSlot; }
            {"namespace":"x","main":{"controls":[
                !for i in range(3) !use A as "item_${i}" at(10 + i * !sizeof<A>);
            ]}}
        )jx");
        require(loops.ok() && loops.layout["instances"]["main/item_2"]["start_index"] == 14,
                "Loop allocation and interpolation");
        auto literal = compiler.compileText("literal", R"jx(!language 5; {"main":{"__jx":"ref","member":"unchanged"}})jx");
        require(literal.ok() && literal.document["main"]["__jx"] == "ref",
                "Ordinary JSON is not an internal syntax node");
        auto invalidExpression = compiler.compileText("invalid", R"jx(!language 5; {"main":{"size":!expr(1 +)}})jx");
        require(!invalidExpression.ok() && invalidExpression.diagnostics.front().source.begin > 0,
                "Malformed runtime expression is located");
        auto vector = compiler.compileText("vector", R"jx(!language 5; {"main":{"size":[!expr(1.0/2.0),16]}})jx");
        require(vector.ok() && vector.document["main"]["size"][0].is_string() &&
                    !vector.document["main"].contains("bindings") &&
                    vector.document["main"]["size"][0].get<std::string>().starts_with('('),
                "Constant vector expressions evaluate in the native definition, without size bindings");
        auto incompatible = compiler.compileText(
            "conditions", "!language 5; !structure A { a: radix<0,15>, condition(once); b: radix<0,15>; }");
        require(incompatible.ok() && incompatible.layout["structures"]["A"]["slot_count"] == 2,
                "Incompatible sources do not share slots");
        auto overflow =
            compiler.compileText("capacity", "!language 5; !structure A { a: radix<0,16777215>; b: radix<0,1>; }");
        require(overflow.ok() && overflow.layout["structures"]["A"]["slot_count"] == 2,
                "Payload capacity starts another slot");
        auto overlap = compiler.compileText(
            "overlap",
            R"jx(!language 5; !structure A { a: ItemSlot; } {"main":{"controls":[!use A as a at(0); !use A as b at(0);]}})jx");
        require(!overlap.ok(), "Overlapping addresses are rejected");
        auto zero = compiler.compileText(
            "zero", R"jx(!language 5; !structure A { a: ItemSlot; } {"main":{"controls":[!use A at(1/0);]}})jx");
        require(!zero.ok() && zero.diagnostics[0].message.find("Division by zero") != std::string::npos,
                "Allocation division by zero");
        Options cycle;
        cycle.resolveImport = [](const std::string&, const std::string&) {
            return Source{"cycle", "!language 5; !import { A } from \"cycle\";"};
        };
        auto cyclic = Compiler(cycle).compileText("cycle", "!language 5; !import { A } from \"cycle\";");
        require(!cyclic.ok(), "Import cycle is rejected");
        require(compiler.compileText("test", source).layout == result.layout,
                "Deterministic layout fingerprint");
        auto emitted = compiler.compileText("emitted", R"jx(!language 5;
            !structure Data { count: radix<0,15>; click: ItemSlot; }
            {"namespace":"test","main":{"controls":[
                !use Data as first at(15);
                {"container":{"type":"panel","controls":[!use Data as nested;]}}
            ]}}
            !emitlayout(first, container/nested) to "@shared/instanceddata.json";
        )jx");
        require(emitted.ok() && emitted.artifacts.size() == 1, "Layout emission returns a pure artifact");
        require(emitted.artifacts[0].path == "@shared/instanceddata.json",
                "Host owns destination resolution");
        const auto& emittedInstances = emitted.artifacts[0].content["instances"];
        require(emittedInstances.contains("main/container/nested") &&
                    emittedInstances["main/container/nested"]["start_index"] == 17,
                "Nested instance has its actual control path and allocation");
        require(emitted.metadata()["artifacts"].size() == 1, "Editor receives emitted layout metadata");
        auto missing = compiler.compileText("missing", R"jx(!language 5;
            !emitlayout(unknown) to "@shared/data.json";
            {"namespace":"x"}
        )jx");
        require(!missing.ok() && missing.artifacts.empty() && missing.diagnostics[0].source.begin > 0,
                "Unknown emitted selector is diagnosed at its source");
        auto ambiguous = compiler.compileText("ambiguous", R"jx(!language 5;
            !structure Data { n: radix<0,1>; }
            {"a":{"controls":[!use Data as data;]},"b":{"controls":[!use Data as data;]}}
            !emitlayout(data) to "data.json";
        )jx");
        require(!ambiguous.ok() && ambiguous.diagnostics[0].message.find("Ambiguous") != std::string::npos,
                "Ambiguous selector requires full path");
        auto selected = compiler.compileText("selected", R"jx(!language 5;
            !structure Data { n: radix<0,1>; }
            {"a":{"controls":[!use Data as data;]},"b":{"controls":[!use Data as data;]}}
            !emitlayout(a/data) to "data.json";
        )jx");
        require(selected.ok() && selected.artifacts[0].content["instances"].size() == 1,
                "Emit only selected instances");
        Options constOptions;
        constOptions.resolveImport = [](const std::string&, const std::string&) {
            return Source{"shared", "!language 5; !export const COUNT = 3; !export structure Cell { item: ItemSlot; progress: radix<0,31>; state: radix<0,1>; }"};
        };
        auto cells = Compiler(constOptions).compileText("cells", R"jx(!language 5;
            !import { COUNT, Cell } from "@shared/protocol.jsonui";
            {"namespace":"test", "grid":{"controls":[
                !for i in range(COUNT) {"cell_${i}":{"controls":[
                    !use Cell as "data_${i}" at(59 + i * !sizeof<Cell>);
                    {"image":{"visible":!ref("data_${i}".progress.present),
                        "property_bag":{"#progress":!ref("data_${i}".progress)},
                        "$index":!ref("data_${i}".item),
                        "grid_position":[!expr(i - (i / 2) * 2), !expr(i / 2)],
                        "size":[!sizeof<Cell>, !expr(!offsetof<"data_${i}"> + 1)]}}
                ]}}
            ]}}
            !emitlayout(grid) to "@shared/layout.json";
        )jx");
        require(cells.ok(), "Shared constants and static grid arithmetic compile");
        require(cells.artifacts[0].content["instances"].size() == 3, "Subtree emission includes every allocated instance");
        require(cells.artifacts[0].content["constants"]["COUNT"] == 3, "Constants accompany generated layout");
        const auto& cell = cells.document["grid"]["controls"][2]["cell_2"]["controls"][1]["image"];
        require(cell["$index"] == 63 && cell["grid_position"] == Json::array({0,1}) && cell["size"] == Json::array({2,64}), "Construction properties are literal integers");
        require(cell["property_bag"]["#progress"] == 0 && !cell["property_bag"].contains("bindings"), "Bag refs bind on owner, not inside the bag");
        bool hasBagTarget = false, hasPresence = false;
        for (const auto& b : cell["bindings"]) {
            hasBagTarget |= b["target_property_name"] == "#progress";
            hasPresence |= b["source_property_name"].get<std::string>().find("#jx_item = -1") != std::string::npos && b["target_property_name"] == "#visible";
        }
        require(hasBagTarget && hasPresence, "Bag relay and item presence are generated");
        auto badArithmetic = compiler.compileText("bad", R"jx(!language 5; {"x":{"size":!expr(1 / 0)}})jx");
        require(!badArithmetic.ok(), "Static divide-by-zero is a compile diagnostic");

        const std::string groupedSource = R"jx(!language 5;
            !structure Cell { progress: radix<0,16>; state: radix<0,1>; item: ItemSlot; }
            {"namespace":"test", "consumer":{"type":"panel","alpha":!ref(cell_0.progress)},
             "root":{"type":"panel","controls":[
                !packgroup shared at(10) !pack_aggressive [
                    !for i in range(8) !use Cell as "cell_${i}"
                ], {"child@test.consumer":{}}
             ]}}
             !emitlayout(root/shared/cell_0) to "layout.json";
        )jx";
        auto grouped = compiler.compileText("grouped", groupedSource);
        require(grouped.ok(), "Cross-instance group compiles");
        require(grouped.document == compiler.compileText("grouped", groupedSource).document, "Free-order packing is deterministic");
        const auto& groupLayout = grouped.artifacts[0].content;
        require(groupLayout["instances"].size() == 8, "Partial layout selection includes all shared-slot owners");
        const auto& group = groupLayout["pack_groups"].begin().value();
        require(group["data_slot_count"] == 2 && group["slot_count"] == 10, "Eight cells pack into two payloads plus eight items");
        require(grouped.document["consumer"]["bindings"][0]["resolve_ancestor_scope"] == true, "Reusable consumer reads owning ancestor");
        require(grouped.document["consumer"]["bindings"][0]["source_control_name"] == "root", "Stable owner name in view binding");
        require(!compiler.compileText("bad", R"jx(!language 5; !structure C { n: radix<0,1>; }
            {"root":{"controls":[!packgroup data !pack_aggressive [!use C as a at(0)]]}})jx").ok(), "Reject member offsets owned by group");
        require(!compiler.compileText("bad", R"jx(!language 5; !structure C { n: radix<0,1>; }
            {"root":{"controls":[!packgroup data !pack_aggressive [!use C as a, !use C as a]]}})jx").ok(), "Reject duplicate logical instance names");
        require(!compiler.compileText("bad", R"jx(!language 5; !structure C { n: radix<0,1>; }
            {"root":{"controls":[!packgroup data !pack_aggressive [!use C as a], !use C as b at(0)]}})jx").ok(), "Reject standalone overlap with group");
        const auto local = compiler.compileText("local", R"jx(!language 5;
            !compiler optimize max
            !const NUGGET = 16;
            !const INGOT = !expr(NUGGET * 9);
            !const BLOCK = INGOT * 9;
            {"root":{"type":"panel", "$caption":"Forge", "$gain":2.0,
                "property_bag":{"#amount":1296,"#capacity":!expr(!ref(this.property.amount) / BLOCK)},
                "text":!ref(this.variable.caption),
                "alpha":!expr(!ref(this.property.amount) * !ref(this.variable.gain)),
                "visible":!expr(0 < !ref(this.property.capacity))}}
        )jx");
        require(local.ok(), "Local property/variable references and dependent constant expressions compile");
        require(local.layout["constants"]["BLOCK"] == 1296, "Constant arithmetic respects precedence and dependencies");
        require(local.document["root"]["text"] == "$caption", "Direct variable reference preserves native variable resolution");
        require(local.document["root"]["bindings"].size() == 3, "Local expressions generate only their destination bindings");
        for (const auto& binding : local.document["root"]["bindings"])
            require(!binding.contains("source_control_name"), "Local properties stay on the consumer");
        require(local.metadata()["language_version"] == 5, "Metadata advertises language version independently of layout schema");
        const auto prefixed = compiler.compileText("quoted", R"jx(!language 5; {"root":{"text":!ref(this.variable."$caption"),
            "alpha":!ref(this.property."#amount")}})jx");
        require(prefixed.ok() && prefixed.document["root"]["text"] == "$caption", "Quoted matching prefixes are accepted");
        for (const auto& code : {
            R"jx(!language 5; {"root":{"alpha":!ref(this.binding.amount)}})jx",
            R"jx(!language 5; {"root":{"alpha":!ref(this.property."$amount")}})jx",
            R"jx(!language 5; {"root":{"collection_index":!indexof(!ref(this.property.amount))}})jx",
            R"jx(!language 5; !structure C { n: radix<0,1>; } {"root":{"controls":[!use C as this]}})jx",
            R"jx(!language 5; !const X = !expr(!ref(this.property.amount)); {})jx",
            R"jx(!language 5; !const X = !expr(1.0 + 2); {})jx",
            R"jx(!language 5; !const X = Y + 1; !const Y = 2; {})jx",
            R"jx(!language 5; !const X = 1 / 0; {})jx",
            R"jx(!language 5; !const X = 9223372036854775807 + 1; {})jx",
            R"jx(!language 5; !const X = -9223372036854775808 / -1; {})jx",
            R"jx(!language 5; !compiler optimize unknown {})jx",
            R"jx(!language 5; !compiler optimize fold maybe {})jx"})
            require(!compiler.compileText("bad-v2", code).ok(), "Reject invalid local references, constants and options");
        const auto large = compiler.compileText("large", R"jx(!language 5; !const BIG = 1000001 * 2;
            !const MIN = -9223372036854775808; {"root":{"size":!expr(BIG + 1)}})jx");
        require(large.ok() && large.document["root"]["size"] == 2000003, "Checked arithmetic supports signed 64-bit constants");
        const auto disabled = compiler.compileText("disabled", R"jx(!language 5; !compiler optimize disable;
            !const N = !expr(2 * 3); {"root":{"alpha":!expr(N * 4)}})jx");
        require(disabled.ok() && disabled.layout["constants"]["N"] == 6 && disabled.document["root"]["alpha"].is_string(),
            "Disabled optional optimization still evaluates mandatory declarations");
        require(!disabled.document["root"].contains("bindings") &&
            disabled.document["root"]["alpha"].get<std::string>().starts_with('('),
            "Unfolded constant values remain native definition-time expressions, without source-less views");
        const auto staticGeometry = compiler.compileText("static-geometry", R"jx(!language 5; !compiler optimize disable
            !const COLUMNS = 4;
            {"grid":{"size":[!expr(COLUMNS * 24),!expr(14 * 18)],
                "grid_position":[!expr(5 - (5 / COLUMNS) * COLUMNS),!expr(5 / COLUMNS)],
                "$gain":2.0,"alpha":!expr(!ref(this.variable.gain) / 2.0)}})jx");
        require(staticGeometry.ok() && !staticGeometry.document["grid"].contains("bindings"),
            "Static sizes, grid positions and variable-only expressions do not create runtime bindings");
        for (const auto& key : {"size", "grid_position"})
            for (const auto& value : staticGeometry.document["grid"][key])
                require(value.is_number_integer(),
                    "Geometry arrays require mandatory constant evaluation even with optimization disabled");
        for (const auto* options : {"max", "disable"}) {
            const auto delimiters = compiler.compileText("native-delimiters", std::string("!language 5; !compiler optimize ") + options + R"jx(
                {"root":{"property_bag":{"#type":4,"#unit":0,
                    "#name":!expr(("%." + 128 * (!ref(this.property.type) = 0) + "s") * "Lava" +
                        ("%." + 128 * (!ref(this.property.type) = 4) + "s") * "Molten Iron"),
                    "#suffix":!expr(("%." + 8 * (!ref(this.property.unit) = 0) + "s") * "K"),
                    "#nested":!expr(3 * ((!ref(this.property.type) + 5) / 6))},
                    "text":!expr(" ( spaced ) " + !ref(this.property.name))}})jx");
            require(delimiters.ok(), "Fuel selectors and nested numeric expressions compile under both option modes");
            for (const auto& binding : delimiters.document["root"]["bindings"]) {
                const auto expression = binding["source_property_name"].get<std::string>();
                require(!std::regex_search(expression, std::regex(R"(\s\))")),
                    "Native group delimiters attach to their final operand instead of following whitespace");
                require(!std::regex_search(expression, std::regex(R"(\)\s*\))")),
                    "Nested closing groups retain their neutral operand separator");
            }
            bool retained = false;
            for (const auto& value : delimiters.document["root"]["property_bag"])
                retained |= value == " ( spaced ) ";
            require(retained, "Whitespace inside literal strings is preserved");
        }
        const auto partial = compiler.compileText("partial", R"jx(!language 5; !compiler optimize constexpr disable
            !compiler optimize fold enable
            {"root":{"alpha":!expr(!ref(this.property.amount) + 2 * 3)}})jx");
        require(partial.ok() && partial.document["root"]["bindings"][0]["source_property_name"].get<std::string>().find("6") != std::string::npos,
            "fold simplifies constant arithmetic subtrees of runtime expressions");
        const auto noFold = compiler.compileText("no-fold", R"jx(!language 5; !compiler optimize disable
            {"root":{"alpha":!expr(!ref(this.property.amount) + 2 * 3)}})jx");
        require(noFold.ok() && noFold.document["root"]["bindings"][0]["source_property_name"].get<std::string>().find("2 * 3") != std::string::npos,
            "disable preserves authored runtime arithmetic");
        const auto constexprOnly = compiler.compileText("constexpr", R"jx(!language 5; !compiler optimize disable
            !compiler optimize constexpr enable
            {"root":{"alpha":!expr(2 * 3)}})jx");
        require(constexprOnly.ok() && constexprOnly.document["root"]["alpha"] == 6, "constexpr may be enabled independently of fold");
        const auto floatExpr = compiler.compileText("float", R"jx(!language 5; !compiler optimize max
            {"root":{"alpha":!expr(1.0 / 2.0)}})jx");
        require(floatExpr.ok() && floatExpr.document["root"]["alpha"].is_string(), "Optimization retains native float expressions");
        require(floatExpr.document["root"]["$jx_literal_0"].is_number_float() &&
            floatExpr.document["root"]["$jx_literal_1"].is_number_float() &&
            !floatExpr.document["root"].contains("bindings"),
            "Definition-time float arithmetic uses typed numeric variables rather than native inline number tokens");
        const std::string navigationSource = R"jx(!language 5; {"namespace":"nav", "base":{"$gain|default":2,"property_bag":{"#value":9}},
            "root@nav.base":{"alpha":!expr(!ref(this.variable.gain) * !ref(this.property.value))}})jx";
        const auto navigation = compiler.compileText("navigation", navigationSource);
        require(navigation.ok(), "Inherited local references compile");
        for (const auto& reference : navigation.references) {
            const auto use = navigationSource.substr(reference.source.begin, reference.source.end - reference.source.begin);
            const auto declaration = navigationSource.substr(reference.definition.begin, reference.definition.end - reference.definition.begin);
            if (use == "this") require(declaration == "\"root@nav.base\"", "this navigates to the current authored control");
            if (use == "gain") require(declaration == "\"$gain|default\"", "Inherited variable navigates to its declaration");
            if (use == "value") require(declaration == "\"#value\"", "Inherited property navigates to its declaration");
        }
        const auto scopes = compiler.compileText("scopes", R"jx(!language 5; {"namespace":"scope", "root":{"property_bag":{"#value":10},
            "controls":[{"peer":{"property_bag":{"#other":20}}},
                {"parent":{"property_bag":{"#value":30},"controls":[
                    {"child":{"property_bag":{"#a":!ref(ancestor.property.value),
                        "#b":!ref(ancestor("root").property.value)}}}]}},
                {"consumer":{"property_bag":{"#c":!ref(sibling.property.other)}}}]}})jx");
        require(scopes.ok(), "Ancestor and sibling scopes compile");
        const auto& child = scopes.document["root"]["controls"][1]["parent"]["controls"][0]["child"];
        require(child["bindings"][0]["source_control_name"] == "parent" &&
            child["bindings"][0]["resolve_ancestor_scope"] == true &&
            child["bindings"][1]["source_control_name"] == "root", "Nearest ancestor and explicit source are retained");
        const auto& sibling = scopes.document["root"]["controls"][2]["consumer"]["bindings"][0];
        require(sibling["source_control_name"] == "peer" && sibling["resolve_sibling_scope"] == true &&
            !sibling.contains("resolve_ancestor_scope"), "Sibling lookup emits a named native scope");
        for (const auto& code : {
            R"jx(!language 5; {"root":{"text":!ref(ancestor.variable.caption)}})jx",
            R"jx(!language 5; {"root":{"text":!ref(ancestor.property.missing)}})jx",
            R"jx(!language 5; {"root":{"controls":[{"a":{"property_bag":{"#x":1}}},{"b":{"property_bag":{"#x":2}}},
                {"c":{"text":!ref(sibling.property.x)}}]}})jx"})
            require(!compiler.compileText("bad-scope", code).ok(), "Missing, ambiguous and construction-time scopes fail clearly");
        auto bounds = compiler.compileText("type-constants", R"jx(!language 5;
            !const MIN = -3;
            !const BASE = 16;
            !structure Bounds { a: radix<MIN, BASE - 1>; b: radix<(MIN + 1), !expr(BASE * 2 - 1)>; }
        )jx");
        require(bounds.ok(), "Radix parameters accept earlier constants and complete integer arithmetic");
        require(bounds.layout["structures"]["Bounds"]["fields"]["a"]["min"] == -3 &&
            bounds.layout["structures"]["Bounds"]["fields"]["b"]["max"] == 31,
            "Radix constant arithmetic retains signed inclusive bounds");
        for (const auto* code : {
            "!language 5; !structure D { a: radix<LATER, 7>; } !const LATER = 0;",
            "!language 5; !structure D { a: radix<0, 1 / 0>; }",
            "!language 5; !structure D { a: radix<0, 1.5>; }",
            "!language 5; !structure D { a: radix<0, 9223372036854775807 + 1>; }",
            "!language 5; !structure D { a: radix<0, !ref(this.property.n)>; }",
            "!language 5; !structure D { a: radix<4, 3>; }"})
            require(!compiler.compileText("bad-type-parameter", code).ok(), "Invalid type parameters fail without runtime lowering");
        const std::string nestedSource = R"jx(!language 5;
            !structure Stats { health: radix<0,15>; click: ItemSlot; }
            !structure Player { stats: Stats; status: radix<0,1>; }
            !structure World { player: Player; age: radix<0,3>; } !collection("world_items");
            {"namespace":"nested","root":{"controls":[
                !use World as world at(2);
                {"value":{"text":!ref(world.player.stats.health),
                    "property_bag":{"#slot":!indexof(!ref(world.player.stats.click)),
                        "#collection":!collectionof(!ref(world.player.stats.health))}}}
            ]}}
            !emitlayout(world) to "world.layout.json";
        )jx";
        auto nested = compiler.compileText("nested", nestedSource);
        require(nested.ok(), "Structures compose through named nested fields at multiple depths");
        const auto& nestedFields = nested.layout["structures"]["World"]["fields"];
        require(nestedFields["player.stats.health"]["collection_name"] == "world_items" &&
            nestedFields["player.stats.click"]["slot_offset"] == 1 &&
            nestedFields["player.status"]["slot_offset"] == 2 && nestedFields["age"]["slot_offset"] == 2,
            "Nested leaves participate in parent packing and inherit the owning default collection");
        require(nested.layout["structures"]["World"]["nested_structures"]["player.stats"] == "Stats" &&
            nested.layout["structures"]["World"]["slot_count"] == 3,
            "Manifest retains nested type paths and the packed physical span");
        const auto& nestedValue = nested.document["root"]["controls"][1]["value"];
        require(nestedValue["property_bag"]["#slot"] == 3 &&
            nestedValue["property_bag"]["#collection"] == "world_items",
            "Nested ItemSlot and collection metadata fold to final physical addresses");
        require(nestedValue["bindings"][0]["source_property_name"] == "#__jx_member_6_player_5_stats_6_health",
            "Native properties encode nested paths without unsupported dotted access");
        require(nested.artifacts.size() == 1 && nested.artifacts[0].content["structures"]["World"] ==
            nested.layout["structures"]["World"], "Selected layout artifacts preserve nested field contracts");
        auto nestedModes = compiler.compileText("nested-modes", R"jx(!language 5;
            !structure Inner { a: radix<0,3>; b: radix<0,3>, collection("explicit"); }
            !structure Outer { first: Inner; second: Inner, collection("override"), condition(once); }
            !collection("outer");
        )jx");
        require(nestedModes.ok() && nestedModes.layout["structures"]["Outer"]["fields"]["first.a"]["collection_name"] == "outer" &&
            nestedModes.layout["structures"]["Outer"]["fields"]["first.b"]["collection_name"] == "explicit" &&
            nestedModes.layout["structures"]["Outer"]["fields"]["second.b"]["collection_name"] == "override" &&
            nestedModes.layout["structures"]["Outer"]["fields"]["second.a"]["condition"] == "once",
            "Nested defaults, explicit child collections and parent modifiers have defined precedence");
        auto nestedArray = compiler.compileText("nested-array", R"jx(!language 5;
            !structure Inner { amount: radix<0,15>; }
            !structure Outer { inner: Inner; }
            {"root":{"controls":[!use in range(2) Outer as data[];
                {"value":{"text":!ref(data[!expandrange(this.property.pick,0,2)].inner.amount)}}]}}
        )jx");
        require(nestedArray.ok(), "Runtime array selectors can target nested radix leaves");
        auto nestedGroup = compiler.compileText("nested-group", R"jx(!language 5;
            !structure Inner { amount: radix<0,15>; }
            !structure Outer { inner: Inner; }
            {"root":{"controls":[!packgroup group [!use Outer as data;],
                {"value":{"text":!ref(data.inner.amount)}}]}}
        )jx");
        require(nestedGroup.ok(), "Pack groups expose nested leaves through their existing owner relays");
        auto nestedCarrier = compiler.compileText("nested-carrier", R"jx(!language 5;
            !const LIMIT = 1073741823;
            !structure Wide { n: radix<0,LIMIT>; } !carrier(30bit);
            !structure Parent { wide: Wide; }
            {"root":{"controls":[!use Parent as data; {"v":{"text":!ref(data.wide.n)}}]}}
        )jx");
        require(nestedCarrier.ok() && nestedCarrier.layout["structures"]["Parent"]["carrier"] == "30bit" &&
            nestedCarrier.layout["structures"]["Parent"]["fields"]["wide.n"]["channel"] == "color_count",
            "Nested structures inherit the wider carrier and emit its channel contract");
        for (const auto* code : {
            "!language 5; !structure Wide { n: radix<0,1073741823>; } !carrier(30bit); !structure P { w: Wide; } !carrier(24bit);",
            "!language 5; !structure Wide { n: radix<0,1073741823>; } !carrier(30bit); !structure P { w: Wide, scope(global); }",
            "!language 5; !structure I { n: radix<0,3>; } !structure P { i: I; __jx_member_1_i_1_n: radix<0,3>; }"})
            require(!compiler.compileText("bad-nested-contract", code).ok(),
                "Nested capacity overrides, incompatible scopes and generated-name collisions are rejected");
        Options nestedImport;
        nestedImport.resolveImport = [](const std::string&, const std::string&) {
            return Source{"nested-library", "!language 5; !export const LIMIT = 16; !structure Inner { n: radix<0,LIMIT - 1>; } !export structure Outer { inner: Inner; }"};
        };
        auto importedNested = Compiler(nestedImport).compileText("nested-import", R"jx(!language 5;
            !import { Outer, LIMIT } from "types.jsonui";
            !structure Local { value: radix<0,LIMIT - 1>; imported: Outer; }
            {"root":{"controls":[!use Local as local; {"v":{"text":!ref(local.imported.inner.n)}}]}}
        )jx");
        require(importedNested.ok(), "Imported constants and exported nested structures retain private child definitions");
        for (const auto* code : {
            "!language 5; !structure Self { child: Self; }",
            "!language 5; !structure Parent { child: Later; } !structure Later { n: radix<0,3>; }",
            "!language 5; !structure Inner { n: radix<0,3>; } !structure Parent { child: Inner; child: ItemSlot; }",
            "!language 5; !structure I { n: radix<0,3>; } !structure P { i: I; } {\"root\":{\"controls\":[!use P as p; {\"v\":{\"text\":!ref(p.i.missing)}}]}}"})
            require(!compiler.compileText("bad-nested", code).ok(), "Recursive, forward, duplicate and missing nested members fail clearly");
        std::cout << "Compiler tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
