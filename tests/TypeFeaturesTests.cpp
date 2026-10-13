#include "BedrockJsonUI/Compiler.hpp"
#include <iostream>
#include <stdexcept>
using namespace bedrock::jsonui;
void check(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}
Result compile(const std::string& body) {
    auto result = Compiler{}.compileText("features", "!language latest;\n" + body);
    if (!result.ok())
        throw std::runtime_error(result.diagnostics.front().message);
    return result;
}
int main() {
    try {
        auto enums = compile(R"(
!const BASE = 8;
!enum Mode : Radix<BASE> { None; Warm = 2; Hot = Warm + 1; Alias = Mode.Hot; }
!enum Empty : Radix<1> {}
!structure Inner { mode: Mode; flag: Boolean; }
!structure Outer { records: Array<Inner, BASE / 2>; bytes: Array<Radix<256>, 2>; matrix: Array<Array<Boolean,2>,2>; item: Array<ItemSlot,2>; }
{"root":{"controls":[!packgroup bus [!use Outer as data];
{"label":{"text":!ref(data.records[BASE / 2 - 1].mode),"alpha":!ref(data.matrix[1][0]),
"property_bag":{"#slot":!indexof(!ref(data.item[1]))},"visible":!expr(!ref(data.records[0].mode) = Mode.Hot)}}]}}
!emitlayout(root) to "layout.json";
)");
        const auto& structure = enums.layout["structures"]["Outer"];
        check(structure["arrays"]["records"] == 4 && structure["arrays"]["matrix[0]"] == 2,
              "Array metadata includes count, not last index");
        check(structure["fields"].size() == 16, "Nested arrays expand all leaves including ItemSlots");
        check(structure["fields"]["records[3].mode"]["enum"]["members"]["Hot"] == 3,
              "Enum values retained on nested leaves");
        check(structure["fields"]["records[0].flag"]["radix"] == 2, "Boolean is the numeric two-state alias");
        check(enums.artifacts[0].content["structures"]["Outer"]["arrays"] == structure["arrays"],
              "Selected layout keeps array type metadata");
        check(enums.document.dump().find("[BASE") == std::string::npos, "Array indices fold at compile time");

        auto transforms = compile(R"(
!const OFFSET = 5;
!structure D {
 a: Radix<256> !transform(V -> !expr((V + OFFSET) / 255.0));
 b: Radix<8> !transform(+OFFSET);
 c: Radix<8> !transform(-2);
 d: Radix<8> !transform(*3);
 e: Radix<8> !transform(/2.0);
}
{"root":{"controls":[!use D as data;
 {"label":{"text":!ref(data.a),"alpha":!ref(data.b),"layer":!ref(data.c)}},
 {"other":{"text":!ref(data.d),"alpha":!ref(data.e)}}]}}
)");
        const auto& consumer = transforms.document["root"]["controls"][1]["label"];
        check(consumer["bindings"].size() == 3 && !consumer.contains("controls"),
              "Exactly one consumer view binding per transformed field");
        check(consumer["bindings"][0]["source_property_name"].get<std::string>().find("#a") !=
                      std::string::npos &&
                  consumer["bindings"][0]["source_property_name"].get<std::string>().find("5") !=
                      std::string::npos,
              "Transform is inline in the source binding that pulls the decoded field");
        check(consumer.dump().find("255.0") != std::string::npos, "Float constants retain native types");
        const auto& reader =
            transforms.document["root"]["controls"][0]["data"]["controls"][0].begin().value();
        for (const auto& binding : reader["bindings"])
            check(binding.value("source_property_name", "").find("jx_transform") == std::string::npos,
                  "Storage reader is not transformed");
        const auto separateConstants = compile(R"(
!structure A { value: Radix<256> !transform(/100.0); }
!structure B { value: Radix<256> !transform(/200.0); }
{"root":{"controls":[!use A as a; !use B as b; {"value":{"text":!ref(a.value),"alpha":!ref(b.value)}}]}}
)");
        const auto& constantsControl = separateConstants.document["root"]["controls"][2]["value"];
        std::vector<Json> literals;
        for (const auto& [name, value] : constantsControl.items())
            if (name.starts_with("$jx_transform_"))
                literals.push_back(value);
        check(literals.size() == 2 && literals[0].is_number_float() && literals[1].is_number_float() &&
                  literals[0] != literals[1],
              "Same-named fields keep distinct typed consumer variables");
        auto grouped = compile(R"(!structure D { n: Radix<16> !transform(*2); }
{"root":{"controls":[!packgroup bus [!use D as data]; {"v":{"text":!ref(data.n)}}]}})");
        check(grouped.document["root"]["controls"].back()["v"]["bindings"].size() == 1,
              "Group transforms do not add helper bindings");

        const auto sameSlot = compile(R"(
!structure Box { other: Radix<1>; value: Radix<16> !transform(X -> !expr(X * this.other)); }
{"root":{"controls":[!use Box as box; {"value":{"text":!ref(box.value)}}]}}
)");
        const auto& sameConsumer = sameSlot.document["root"]["controls"][1]["value"];
        check(sameConsumer["bindings"].size() == 1 &&
                  sameConsumer["bindings"][0]["source_property_name"].get<std::string>().find("#other") !=
                      std::string::npos,
              "Self fields inline into the existing consumer expression");
        check(!sameSlot.document["root"]["controls"][0]["box"].contains("bindings"),
              "Same-slot self fields need no transport relays");
        const auto nestedSelf = compile(R"(
!compiler optimize names disable;
!const INDEX = 1;
!structure Box { value: Radix<16> !transform(X -> !expr(X * this.other)); other: Radix<4> !transform(+1); }
!structure Pair { a: Box; b: Box; boxes: Array<Box,2>; value: Radix<16> !transform(X -> !expr(X + this.a.value + this.boxes[INDEX].value)); }
{"root":{"controls":[!packgroup bus [!use Pair as p]; {"value":{"text":!ref(p.value),"alpha":!ref(p.boxes[1].value)}}]}}
!emitlayout(root) to "layout.json";
)");
        const auto& nestedBindings = nestedSelf.document["root"]["controls"].back()["value"]["bindings"];
        check(nestedBindings.size() == 2 &&
                  nestedBindings[1]["source_property_name"].get<std::string>().find("boxes_open_1_close_") !=
                      std::string::npos &&
                  nestedBindings[1]["source_property_name"].get<std::string>().find("boxes_open_0_close_") ==
                      std::string::npos,
              "Embedding and array replication rebase lexical this fields");
        check(nestedSelf.artifacts[0].content["structures"]["Pair"]["fields"]["boxes[1].value"]["transform"]
                                             [2]["member"] == "boxes[1].other",
              "Layout preserves rebased self paths without authored source locations");
        const auto acrossSlots = compile(R"(
!structure Data { wide: Radix<2147483648>; value: Radix<16> !transform(X -> !expr(X * this.wide)); }
{"root":{"controls":[!use Data as data; {"value":{"text":!ref(data.value)}}]}}
)");
        const auto& crossData = acrossSlots.document["root"]["controls"][0]["data"];
        check(crossData["controls"].size() == 2 && crossData["bindings"].size() == 2,
              "Cross-slot self transform shares raw leaves at its instance control");
        const auto& crossConsumer = acrossSlots.document["root"]["controls"][1]["value"];
        check(crossConsumer["bindings"].size() == 1 &&
                  crossConsumer["bindings"][0]["source_control_name"] == "data",
              "Cross-slot transform still needs only one consumer expression");
        for (const auto& invalid :
             {"!structure D { n: Radix<4> !transform(X -> (X * this.n)); }",
              "!structure D { n: Radix<4> !transform(X -> !expr(X * this.n)); }",
              "!structure D { a: Radix<4> !transform(X -> !expr(this.b)); b: Radix<4> !transform(X -> "
              "!expr(this.a)); }",
              "!structure D { a: Radix<4> !transform(X -> !expr(this.missing)); }",
              "!structure I { n: Radix<4>; } !structure D { i: I; a: Radix<4> !transform(X -> "
              "!expr(this.i)); }",
              "!structure D { item: ItemSlot; a: Radix<4> !transform(X -> !expr(this.item)); }",
              "!structure D { values: Array<Boolean,2>; a: Radix<4> !transform(X -> !expr(this.values[2])); "
              "}"})
            check(!Compiler{}.compileText("invalid-self", "!language latest; " + std::string(invalid)).ok(),
                  "Invalid, cyclic or nonnumeric self reference is rejected");
        check(!Compiler{}
                   .compileText("old-self", "!language 6; !structure D { a: Radix<4>; b: Radix<4> "
                                            "!transform(X -> !expr(X * this.a)); }")
                   .ok(),
              "Self transforms require language 7");
        Options importedOptions;
        importedOptions.resolveImport = [](const std::string&, const std::string&) {
            return Source{"types", R"(!language 7;
!structure Inner { factor: Radix<4>; value: Radix<16> !transform(X -> !expr(X * this.factor)); }
!export structure Public { records: Array<Array<Inner,2>,2>; }
)"};
        };
        const auto importedSelf = Compiler(importedOptions).compileText("imported", R"(!language 7;
!import { Public } from "types.jsonui";
!structure Local { stored: Public; }
{"root":{"controls":[!use Local as data; {"value":{"text":!ref(data.stored.records[1][1].value)}}]}}
)");
        check(importedSelf.ok() && importedSelf.document.dump().find("records_open_1_close__open_1_close_") !=
                                       std::string::npos,
              "Imported private transforms rebase through multidimensional arrays and embedding");
        std::string deep = "!structure Deep { n0: Radix<2>;";
        for (int index = 1; index <= 129; ++index)
            deep += "n" + std::to_string(index) + ": Radix<2> !transform(X -> !expr(this.n" +
                    std::to_string(index - 1) + "));";
        deep += "}";
        check(!Compiler{}.compileText("deep", "!language 7; " + deep).ok(),
              "Dependency depth is checked even when earlier dependencies were already visited");
        auto macros = compile(R"(
#definition BYTE Radix<256>
#definition OFFSET 4
#definition TWICE !transform(*2)
!using R = Radix;
!using B = Boolean;
!using A = Array;
!using I = Integer;
!enum State : R<4> { Zero; One; }
!using Status = State;
!structure Data { n: BYTE TWICE; flags: A<B,2>; state: Status; }
!using Record = Data;
!const N = OFFSET;
!using COUNT = N;
{"namespace":"macro", !template<I K> "value":{"text":!expr(K + COUNT)},
"root":{"controls":[!use Record as record; {"v@value<Status.One>":{"text":!ref(record.n)}}]},"literal":"BYTE OFFSET"}
)");
        check(macros.document["literal"] == "BYTE OFFSET" && macros.layout["constants"]["COUNT"] == 4,
              "Token macros ignore strings; constant aliases keep values");
        check(macros.layout["structures"]["Record"]["fields"]["n"]["radix"] == 256,
              "Aliases and macros compose with normal packing");
        check(macros.layout["structures"]["Record"]["fields"]["state"]["enum"]["name"] == "Status",
              "Enum alias keeps qualified member namespace");
        for (const auto& invalid :
             {"!structure D { n: radix<0,1>; }",
              "!structure D { n: Radix<0,1>; }",
              "!structure D { n: boolean; }",
              "{!template<integer I> \"x\":{}}",
              "!structure D { n: Radix<0>; }",
              "!structure D { n: Radix<2147483649>; }",
              "!enum E : Radix<2> { A; B; C; }",
              "!enum E : Radix<2> { A=-1; }",
              "!enum E : Radix<2> { A; A; }",
              "!enum E : Radix<2> {} {\"x\":E.Unknown}",
              "!structure D { n: Array<Boolean,0>; }",
              "!structure D { n: Array<Boolean,1.5>; }",
              "!structure D { n: Array<Boolean,10001>; }",
              "!structure D { n: Array<Array<Radix<2>,10000>,10000>; }",
              "!structure D { n: Array<Boolean,2>; } {\"root\":{\"controls\":[!use D as d; "
              "{\"v\":{\"text\":!ref(d.n[2])}}]}}",
              "!structure D { n: ItemSlot !transform(+1); }",
              "!structure D { n: Radix<8> !transform(V -> !expr(MISSING + V)); }",
              "!structure D { n: Radix<8> !transform(V -> !expr(!ref(this.property.x) + V)); }",
              "#definition A B\n#definition B A\n!const N = A;",
              "#definition A 2\n#definition A 3\n{}",
              "!using R = Radix; !enum R : Radix<2> {}",
              "!const Boolean = 2;",
              "!using R = Radix; !const R = 2;",
              "!using X = Missing;",
              "!using Boolean = Radix;",
              "!using X = Radix; !using X = Boolean;"}) {
            auto result = Compiler{}.compileText("invalid", "!language latest;\n" + std::string(invalid));
            check(!result.ok() && result.artifacts.empty(), "Expected rejection: " + std::string(invalid));
        }
        std::string library = R"(!language latest;
!enum Private : Radix<3> { A; B; C; }
!export enum Public : Radix<4> { X; Y=3; }
!export using R = Radix;
!structure Child { kind: Private; }
!export structure Parent { children: Array<Child,2>; }
)";
        Options options;
        options.resolveImport = [&](const auto&, const auto&) { return Source{"library", library}; };
        auto imported = Compiler(options).compileText(
            "entry", R"(!language latest; !import { Parent, Public, R } from "lib";
!structure Data { parent: Parent; value: R<4>; state: Public; }
{"root":{"controls":[!use Data as data; {"v":{"text":!ref(data.parent.children[1].kind),"alpha":Public.Y}}]}})");
        check(imported.ok(), imported.ok() ? "" : imported.diagnostics.front().message);
        check(imported.layout["structures"]["Data"]["fields"]["parent.children[1].kind"]["enum"]["members"]
                             ["C"] == 2,
              "An exported parent keeps its private nested enum and array contracts");
        for (const auto& feature :
             {"!structure D { n: Boolean; }", "!structure D { n: Array<ItemSlot,2>; }", "!using R = Radix;",
              "#definition N 1\n!const X = N;", "!structure D { n: Radix<2> !transform(+1); }"}) {
            auto result = Compiler{}.compileText("version", "!language 5;\n" + std::string(feature));
            check(!result.ok() &&
                      result.diagnostics.front().message.find("requires !language 6") != std::string::npos,
                  "New feature must respect language version");
        }
        std::cout
            << "Enums, Pascal types, fixed arrays, inline transforms, token macros and aliases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
