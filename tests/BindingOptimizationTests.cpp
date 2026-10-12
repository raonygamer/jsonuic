#include "BedrockJsonUI/Compiler.hpp"
#include <iostream>
#include <stdexcept>
using namespace bedrock::jsonui;
namespace {
void require(bool value, const std::string& message) {
    if (!value)
        throw std::runtime_error(message);
}
Result compile(const std::string& body, bool optimize = true) {
    auto result = Compiler{}.compileText("binding-optimization",
                                         "!language latest;\n!compiler optimize bindings " +
                                             std::string(optimize ? "enable;\n" : "disable;\n") + body);
    if (!result.ok())
        throw std::runtime_error(result.diagnostics.front().message);
    return result;
}
size_t count(const Json& value, const std::string& prefix) {
    size_t result = 0;
    if (value.is_object()) {
        for (const auto& binding : value.value("bindings", Json::array()))
            result += binding.value("target_property_name", "").starts_with(prefix);
        for (const auto& child : value)
            result += count(child, prefix);
    } else if (value.is_array())
        for (const auto& child : value)
            result += count(child, prefix);
    return result;
}
const Json& child(const Result& result, size_t index, const std::string& name) {
    return result.document["root"]["controls"][index][name];
}
} // namespace
int main() {
    try {
        const std::string repeated = R"jx(
!structure Packet { Value: Radix<256>; Active: Boolean; Masked: Radix<16> !transform(X -> !expr(X * this.Active)); }
{"root":{"type":"panel","controls":[!packgroup Bus [!use Packet as Data];
    {"a":{"alpha":!expr(!ref(Data.Value) + !ref(Data.Value))}},
    {"b":{"alpha":!expr(!ref(Data.Masked) + !ref(Data.Masked))}}]}}
!emitlayout(root) to "layout.json";
)jx";
        auto optimized = compile(repeated), baseline = compile(repeated, false);
        require(optimized.layout == baseline.layout &&
                    optimized.artifacts[0].content == baseline.artifacts[0].content,
                "Binding optimization never changes slot layout, transforms or its compatibility hash");
        const auto& a = child(optimized, 1, "a");
        require(a["bindings"].size() == 1 && a["bindings"][0]["source_control_name"] == "root" &&
                    a["bindings"][0]["resolve_ancestor_scope"] == true,
                "Repeated simple references fuse into one expression with the original source scope");
        const auto& b = child(optimized, 2, "b");
        require(b["bindings"].size() == 2 && count(b, "#jx_ref_") == 1,
                "A repeated transformed read has one calculation producer, instead of duplicated inline "
                "arithmetic");
        require(count(baseline.document, "#jx_ref_") == 4,
                "The bindings option supplies an unoptimized baseline");
        const auto floatCse = compile(R"jx(
!structure Packet { Value: Radix<256> !transform(/100.0); }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"alpha":!expr(!ref(Data.Value) + !ref(Data.Value))}}]}}
)jx");
        require(child(floatCse, 1, "a")["bindings"].size() == 2 && count(floatCse.document, "#jx_ref_") == 1,
                "Equal typed literals with different generated names share one transformed calculation");

        const auto reusedOutput = compile(R"jx(
!structure Packet { Value: Radix<16>; }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"property_bag":{"#value":!ref(Data.Value)},"visible":!expr(!ref(Data.Value) > 0)}}]}}
)jx");
        require(child(reusedOutput, 1, "a")["bindings"].size() == 2 &&
                    count(reusedOutput.document, "#jx_ref_") == 0,
                "An existing output property supplies an identical read without another temporary import");

        const std::string shared = R"jx(
!structure Packet { Value: Radix<256>; }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"alpha":!expr(!ref(Data.Value) / 100.0)}},
{"b":{"alpha":!expr(!ref(Data.Value) / 100.0)}}]}}
)jx";
        auto hoisted = compile(shared);
        require(count(hoisted.document, "#jx_shared_") == 1 &&
                    child(hoisted, 1, "a")["bindings"].size() == 1 &&
                    child(hoisted, 2, "b")["bindings"].size() == 1,
                "Identical computations across controls are hoisted to their proven pack-group owner");
        bool typedLiteral = false;
        for (auto it = hoisted.document["root"].begin(); it != hoisted.document["root"].end(); ++it)
            if (it.key().starts_with("$jx_shared_literal_"))
                typedLiteral |= it.value().is_number_float() && it.value() == 100.0;
        require(typedLiteral,
                "Hoisted expressions keep floats as typed construction variables at their new owner");
        require(hoisted.document == compile(shared).document, "Optimization output is deterministic");

        const auto local = compile(R"jx(
!structure Packet { Value: Radix<16>; }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"property_bag":{"#factor":2},"alpha":!expr(!ref(Data.Value) * !ref(this.property.factor))}},
{"b":{"property_bag":{"#factor":3},"alpha":!expr(!ref(Data.Value) * !ref(this.property.factor))}}]}}
)jx");
        require(child(local, 1, "a")["bindings"].size() == 2 && count(local.document, "#jx_shared_") == 0,
                "Local property dependencies are neither rebound to a foreign property bag nor hoisted");

        const auto scopes = compile(R"jx(
{"root":{"alpha":!expr(!ref(ancestor("external").property.value) + !ref(sibling("external").property.value))}}
)jx");
        require(scopes.document["root"]["bindings"].size() == 3,
                "Equal source names with different scope flags do not fuse or deduplicate");

        const auto quoted = compile(R"jx(
!structure Packet { Value: Radix<16>; }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"text":!expr("literal #jx_ref_0" + !ref(Data.Value))}}]}}
)jx");
        bool retained = false;
        for (auto it = child(quoted, 1, "a").begin(); it != child(quoted, 1, "a").end(); ++it)
            if (it.key().starts_with('$'))
                retained |= it.value() == "literal #jx_ref_0";
        require(retained, "Binding token rewrites preserve literal string contents");

        const auto controls = compile(R"jx(
!structure Packet { Value: Radix<16>; }
{"root":{"controls":[!packgroup Bus [!use Packet as Data];
{"a":{"bindings":[{"binding_type":"view","source_control_name":"external",
"source_property_name":"(#value * 2)","target_property_name":"#authored","binding_condition":"once"}],
"alpha":!expr(!ref(Data.Value) / 10.0)}}]}}
)jx");
        require(child(controls, 1, "a")["bindings"][0] == Json({{"binding_type", "view"},
                                                                {"source_control_name", "external"},
                                                                {"source_property_name", "(#value * 2)"},
                                                                {"target_property_name", "#authored"},
                                                                {"binding_condition", "once"}}),
                "Authored binding order, expressions and scheduling are untouched");
        const auto disabled =
            Compiler{}.compileText("disable", "!language latest; !compiler optimize disable; " + shared);
        require(disabled.ok() && count(disabled.document, "#jx_shared_") == 0 &&
                    count(disabled.document, "#jx_ref_") == 2,
                "The global disable option also disables CSE, binding fusion and hoisting");
        std::cout << "Binding fusion, CSE, typed hoisting, scope isolation and stable layout passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
