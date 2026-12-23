#include "jsonuic/ObjectFile.hpp"
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
using namespace jsonuic;
namespace {
void check(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}
const std::map<std::string, std::string> library = {
    {"frame.jsonui", "!language latest; !export structure HudFrame { Rate: Radix<1000> !transform(/10.0); "
                     "Level: Radix<16>; Flag: Boolean; }"},
    {"other_frame.jsonui", "!language latest; !export structure HudFrame { Rate: Radix<1000>; }"},
    {"wrench_hud.jsonui", R"(!language latest; !import { HudFrame } from "frame.jsonui";
{"namespace":"wrench_hud",
 !template<Instance<HudFrame> F> "panel":{"type":"label","text":!ref(F.Rate),
   "controls":[{"inner@wrench_hud.leaf<F>":{}}]},
 !template<Instance<HudFrame> G> "leaf":{"type":"label","text":!ref(G.Level)}})"},
    {"old.jsonui", R"(!language 8; {"namespace":"old","plain":{"type":"panel"}})"},
};
Options options() {
    Options result;
    result.resolveImport = [](const std::string&, const std::string& specifier) {
        if (!library.contains(specifier))
            throw std::runtime_error("No such import: " + specifier);
        return Source{specifier, library.at(specifier)};
    };
    return result;
}
std::string header(bool optimized) {
    return optimized ? "!language latest;\n" : "!language latest;\n!compiler optimize disable;\n";
}
// Every successful case must agree across the direct, object and decoded-object paths.
Result compile(const std::string& body, bool optimized) {
    const Compiler compiler(options());
    const auto source = header(optimized) + body;
    auto direct = compiler.compileText("entry.jsonui", source);
    if (!direct.ok())
        throw std::runtime_error("Unexpected error: " + direct.diagnostics.front().message);
    auto build = compiler.compileObject("entry.jsonui", source);
    check(build.result.ok(), "Object compile failed");
    // Separate compilation links external definitions from their own objects.
    std::vector<ObjectFile> objects{build.object};
    if (source.find("wrench_hud.jsonui") != std::string::npos)
        objects.push_back(compiler.compileObject("wrench_hud.jsonui", library.at("wrench_hud.jsonui")).object);
    const auto linkedAll = compiler.linkObjects(objects);
    check(!linkedAll.empty(), "Link produced no result");
    const auto& linked = linkedAll.front();
    if (!linked.ok())
        throw std::runtime_error("Link failed: " + linked.diagnostics.front().message);
    check(linked.ok() && linked.document == direct.document && linked.layout == direct.layout,
          "Object link output differs from direct compilation:\n" + source);
    const auto bytes = build.object.encode();
    const auto decoded = ObjectFile::decode({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, false);
    objects.front() = decoded;
    check(compiler.linkObjects(objects).front().document == direct.document, "Decoded object output differs");
    auto warm = compiler.compileObject("entry.jsonui", source, &build.object);
    objects.front() = warm.object;
    check(warm.result.ok() && compiler.linkObjects(objects).front().document == direct.document,
          "Warm incremental output differs");
    check(compiler.compileText("entry.jsonui", source).document == direct.document, "Nondeterministic output");
    return direct;
}
void error(const std::string& body, const std::string& expected, const std::string& head = header(true)) {
    const auto result = Compiler(options()).compileText("entry.jsonui", head + body);
    check(!result.ok(), "Expected error: " + expected);
    check(result.diagnostics.front().message.find(expected) != std::string::npos,
          "Expected '" + expected + "', received '" + result.diagnostics.front().message + "'");
    check(result.artifacts.empty(), "Failed compilation exposes artifacts");
}
const Json* find(const Json& node, const std::function<bool(const std::string&, const Json&)>& match) {
    if (node.is_object())
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (match(it.key(), it.value()))
                return &it.value();
            if (const auto* found = find(it.value(), match))
                return found;
        }
    if (node.is_array())
        for (const auto& item : node)
            if (const auto* found = find(item, match))
                return found;
    return nullptr;
}
const Json& control(const Json& document, const std::string& name) {
    const auto* found = find(document, [&](const std::string& key, const Json& value) {
        return value.is_object() && key.substr(0, key.find('@')) == name;
    });
    check(found, "Missing control " + name);
    return *found;
}
std::vector<Json> bindingsFrom(const Json& node, const std::string& source) {
    std::vector<Json> result;
    std::function<void(const Json&)> walk = [&](const Json& value) {
        if (value.is_object()) {
            if (value.value("source_control_name", "") == source)
                result.push_back(value);
            for (const auto& [key, child] : value.items())
                walk(child);
        } else if (value.is_array())
            for (const auto& child : value)
                walk(child);
    };
    walk(node);
    return result;
}
std::set<std::string> relayed(const Json& instance) {
    std::set<std::string> result;
    for (const auto& binding : instance.value("bindings", Json::array()))
        if (binding.value("binding_type", "") == "view")
            result.insert(binding.value("target_property_name", ""));
    return result;
}
const std::string Local = R"(!structure Ctx { Rate: Radix<1000> !transform(/10.0); Level: Radix<16>;
 Ratio: Radix<16> !transform(V -> !expr(V * 1.0 / (this.Level + 1))); Item: ItemSlot; }
!structure Other { Rate: Radix<1000>; }
)";
} // namespace
int main() {
    try {
        for (const bool optimized : {true, false}) {
            const auto mode = std::string(optimized ? " (optimized)" : " (unoptimized)");
            // A generic definition, one site variable, relays on the instance control.
            const auto basic = compile(Local + R"({"namespace":"t",
 !template<Instance<Ctx> F> "panel":{"type":"label","text":!ref(F.Rate),"alpha":!ref(F.Ratio)},
 "root":{"type":"panel","controls":[!use Ctx as frame; !use Ctx as unused; {"w@t.panel<frame>":{}}]}})",
                                       optimized);
            const auto& doc = basic.document;
            check(doc.contains("panel") && !doc.contains("panel__jx_template_0"),
                  "Instance-only template keeps its authored name" + mode);
            check(doc["root"]["controls"][2].contains("w@t.panel"), "Site loses its template arguments" + mode);
            check(doc["root"]["controls"][2]["w@t.panel"] == Json({{"$jx_instance_F", "frame"}}),
                  "Site passes the instance control name" + mode);
            const auto consumers = bindingsFrom(doc["panel"], "$jx_instance_F");
            check(consumers.size() >= 2, "Template reads through its instance variable" + mode);
            check(doc["panel"].dump().find("10.0") != std::string::npos ||
                      doc["panel"].dump().find("$jx_transform") != std::string::npos,
                  "Field transform stays in the consumer" + mode);
            check(doc["panel"].dump().find("#Level") != std::string::npos,
                  "Cross-field transform reads its dependency from the instance control" + mode);
            const auto& frame = control(doc, "frame");
            check(relayed(frame) == std::set<std::string>{"#Rate", "#Level", "#Ratio"},
                  "Exported instance relays every raw data leaf, never ItemSlots" + mode);
            check(relayed(control(doc, "unused")).empty(), "Unexported instances keep their output" + mode);
            check(basic.layout["instances"].contains("root/frame"), "Exported instance stays in the layout" + mode);

            // Forwarding: a different parameter name is assigned, the same name is inherited.
            const auto forwarded = compile(Local + R"({"namespace":"t",
 !template<Instance<Ctx> A> "outer":{"controls":[{"mid@t.middle<A>":{}}]},
 !template<Instance<Ctx> B> "middle":{"controls":[{"leaf@t.leaf<B>":{}},{"same@t.middle2<B>":{}}]},
 !template<Instance<Ctx> B> "middle2":{"type":"label","text":!ref(B.Level)},
 !template<Instance<Ctx> C> "leaf":{"type":"label","text":!ref(C.Rate)},
 "root":{"controls":[!use Ctx as frame; {"o@t.outer<frame>":{}}]}})",
                                           optimized);
            const auto& fdoc = forwarded.document;
            check(fdoc["outer"]["controls"][0]["mid@t.middle"] == Json({{"$jx_instance_B", "$jx_instance_A"}}),
                  "Forwarding assigns the callee variable from the caller variable" + mode);
            check(fdoc["middle"]["controls"][0]["leaf@t.leaf"] == Json({{"$jx_instance_C", "$jx_instance_B"}}),
                  "Nested forwarding" + mode);
            check(fdoc["middle"]["controls"][1]["same@t.middle2"] == Json::object(),
                  "Same-named forwarding inherits instead of self-assigning" + mode);
            check(relayed(control(fdoc, "frame")).size() == 3, "Forwarded instance is exported" + mode);

            // Many sites share one definition; distinct instances keep distinct variables.
            const auto many = compile(Local + R"({"namespace":"t",
 !template<Instance<Ctx> F, Instance<Other> O> "pair":{"type":"label","text":!expr(!ref(F.Rate) + !ref(O.Rate))},
 "root":{"controls":[!use Ctx as a; !use Ctx as b; !use Other as o;
   {"x@t.pair<a, o>":{}}, {"y@t.pair<b,o>":{}}, {"nest":{"controls":[{"z@t.pair< a , o >":{}}]}}]}})",
                                      optimized);
            const auto& mdoc = many.document;
            check(mdoc.contains("pair") && mdoc.size() == 3, "One generic definition for every site" + mode);
            check(mdoc["root"]["controls"][3]["x@t.pair"] ==
                      Json({{"$jx_instance_F", "a"}, {"$jx_instance_O", "o"}}),
                  "Multiple Instance parameters" + mode);
            check(mdoc["root"]["controls"][4]["y@t.pair"]["$jx_instance_F"] == "b", "Second site" + mode);
            check(control(mdoc, "z")["$jx_instance_F"] == "a", "Deeper descendant site with spacing" + mode);

            // Mixed parameters specialize the other kinds only.
            const auto mixed = compile(Local + R"({"namespace":"t",
 !template<Integer N, Instance<Ctx> F> "row":{"type":"label","text":!ref(F.Rate),"layer":N},
 "root":{"controls":[!use Ctx as a; !use Ctx as b; {"x@t.row<1, a>":{}}, {"y@t.row<1, b>":{}}, {"z@t.row<2, a>":{}}]}})",
                                       optimized);
            size_t rows = 0;
            for (const auto& [key, value] : mixed.document.items())
                rows += key.starts_with("row__jx_template_");
            check(rows == 2 || optimized, "Instance arguments do not multiply specializations" + mode);
            check(control(mixed.document, "y")["$jx_instance_F"] == "b", "Mixed site variable" + mode);

            // Cross-file instantiation through an imported template.
            const auto imported = compile(R"(!import { HudFrame } from "frame.jsonui";
!import { panel } from "wrench_hud.jsonui";
{"namespace":"hud_root","root":{"controls":[!use HudFrame as frame;
  {"wrench@wrench_hud.panel<frame>":{}}, {"short@panel<frame>":{}}]}})",
                                          optimized);
            const auto& idoc = imported.document;
            check(idoc["root"]["controls"][1]["wrench@wrench_hud.panel"]["$jx_instance_F"] == "frame",
                  "Qualified imported template" + mode);
            check(idoc["root"]["controls"][2].contains("short@wrench_hud.panel"),
                  "Unqualified imported template resolves to its namespace" + mode);
            check(!idoc.contains("panel") && !idoc.contains("leaf"),
                  "Imported templates are not copied into the importer" + mode);
            check(relayed(control(idoc, "frame")).size() == 3, "Imported use exports the instance" + mode);
            const auto library = compile(R"(!import { HudFrame } from "frame.jsonui";
{"namespace":"wrench_hud",
 !template<Instance<HudFrame> F> "panel":{"type":"label","text":!ref(F.Rate)}})",
                                         optimized);
            check(library.document.contains("panel") && bindingsFrom(library.document, "$jx_instance_F").size() == 1,
                  "An uninstantiated Instance template still compiles to a definition" + mode);
        }

        // Sites in the right place, errors in the wrong one.
        const std::string tpl = Local + R"({"namespace":"t",
 !template<Instance<Ctx> F> "panel":{"type":"label","text":!ref(F.Rate)},)";
        error(tpl + R"("root":{"controls":[{"a":{"controls":[!use Ctx as frame;]}}, {"w@t.panel<frame>":{}}]}})",
              "must be declared by an ancestor");
        error(tpl + R"("root":{"controls":[{"w@t.panel<frame>":{}}]}, "other":{"controls":[!use Ctx as frame;]}})",
              "Unknown instance 'frame'");
        error(tpl + R"("root":{"controls":[!use Other as frame; {"w@t.panel<frame>":{}}]}})",
              "requires Instance<Ctx>, received Other instance 'frame'");
        error(tpl + R"("root":{"controls":[!packgroup bus [!use Ctx as frame]; {"w@t.panel<frame>":{}}]}})",
              "Pack group instance 'frame' cannot be an Instance argument");
        error(tpl + R"("root":{"controls":[!use Ctx as frame; {"w@t.panel<\"frame\">":{}}]}})",
              "requires the name of an ancestor's !use instance");
        error(tpl + R"("root":{"controls":[!use Ctx as frame; {"w@t.panel<frame, frame>":{}}]}})",
              "argument count mismatch");
        error(tpl + R"("root":{"controls":[!use Ctx as frame; {"w@t.panel":{}}]}})", "explicit <...> arguments");
        error(tpl + R"("root":{"controls":[!use Ctx as frame; {"w@t.panel<frame>":[]}]}})",
              "require a control body object");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"text":!ref(F.Item)}})",
              "ItemSlot identities");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"visible":!ref(F.Rate.present)}})",
              ".present");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"text":!ref(F[0].Rate)}})",
              "cannot be indexed");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"property_bag":{"#i":!indexof(!ref(F.Item))}}})",
              "no compile-time slot");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"text":!ref(F.Missing)}})",
              "Unknown member 'Missing'");
        error(Local + R"({"namespace":"t", !template<Instance<Integer> F> "p":{}})", "Instance requires a structure type");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{"controls":[{"x@t.q<F>":{}}]},
 !template<Instance<Other> G> "q":{}})",
              "requires Instance<Other>, received Instance<Ctx>");
        error(Local + R"({"namespace":"t", !template<Integer N> "p":{},
 "root":{"controls":[!use Ctx as frame; {"x@t.p<frame>":{}}]}})",
              "");
        error(Local + R"({"namespace":"t", !template<Control C> "holder":{"controls":[{"x@C":{}}]},
 !template<Instance<Ctx> F> "panel":{},
 "root":{"controls":[!use Ctx as frame; {"h@t.holder<t.panel<frame>>":{}}]}})",
              "Control template arguments cannot pass Instance arguments");
        error(R"({"namespace":"x","root":{"controls":[{"w@wrench_hud.panel<frame>":{}}]}})",
              "import it with !import");
        error(R"(!import { HudFrame } from "other_frame.jsonui"; !import { panel } from "wrench_hud.jsonui";
{"namespace":"x","root":{"controls":[!use HudFrame as frame; {"w@wrench_hud.panel<frame>":{}}]}})",
              "requires Instance<HudFrame>, received HudFrame instance 'frame'");
        error(R"(!import { panel } from "wrench_hud.jsonui"; !import { panel } from "wrench_hud.jsonui"; {})",
              "Duplicate import");
        error(Local + R"({"namespace":"t", !template<Instance<Ctx> F> "p":{}})", "requires !language 9",
              "!language 8;\n");
        // Language 8 sources keep compiling unchanged next to language 9 features.
        check(Compiler(options()).compileText("old", library.at("old.jsonui")).ok(), "Language 8 still compiles");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "Instance template tests passed\n";
}
