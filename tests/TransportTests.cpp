#include "jsonuic/ObjectFile.hpp"
#include <algorithm>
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
    {"frame.jsonui", R"(!language 9;
!structure Section { Level: Radix<100>; Label: ResizableString<10>; }
!export structure HudFrame { Main: Section; Title: ConstantString<6>; } !transport(Binding, "#hud_subtitle_text_string");)"},
    {"panel.jsonui", R"(!language 9; !import { HudFrame } from "frame.jsonui";
{"namespace":"panels", !template<Instance<HudFrame> F> "panel":{"type":"label","text":!ref(F.Main.Label),
 "property_bag":{"#level":!ref(F.Main.Level)}}})"},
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
Result ok(const std::string& source) {
    const Compiler compiler(options());
    auto direct = compiler.compileText("entry.jsonui", source);
    if (!direct.ok())
        throw std::runtime_error("Unexpected error: " + direct.diagnostics.front().message + "\n" + source);
    auto build = compiler.compileObject("entry.jsonui", source);
    std::vector<ObjectFile> objects{build.object};
    if (source.find("panel.jsonui") != std::string::npos)
        objects.push_back(compiler.compileObject("panel.jsonui", library.at("panel.jsonui")).object);
    const auto linked = compiler.linkObjects(objects);
    check(linked.front().ok() && linked.front().document == direct.document && linked.front().layout == direct.layout,
          "Object path differs\n" + source);
    auto warm = compiler.compileObject("entry.jsonui", source, &build.object);
    objects.front() = warm.object;
    check(compiler.linkObjects(objects).front().document == direct.document, "Warm path differs\n" + source);
    check(compiler.compileText("entry.jsonui", source).document == direct.document, "Nondeterministic\n" + source);
    return direct;
}
void error(const std::string& source, const std::string& expected) {
    const auto result = Compiler(options()).compileText("entry.jsonui", source);
    check(!result.ok(), "Expected error '" + expected + "' for\n" + source);
    check(result.diagnostics.front().message.find(expected) != std::string::npos,
          "Expected '" + expected + "', received '" + result.diagnostics.front().message + "'");
}
const Json& find(const Json& node, const std::string& name) {
    if (node.is_object())
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key().substr(0, it.key().find('@')) == name && it.value().is_object())
                return it.value();
            try {
                return find(it.value(), name);
            } catch (const std::out_of_range&) {
            }
        }
    if (node.is_array())
        for (const auto& item : node)
            try {
                return find(item, name);
            } catch (const std::out_of_range&) {
            }
    throw std::out_of_range(name);
}
const std::string V9 = "!language 9;\n";
const std::string Frame = R"(!structure Row { Code: Radix<100>; Label: ResizableString<20>; }
!structure Wrench { Rows: Array<Row, 2>; Title: ConstantString<5>; }
!structure Oxygen { Level: Radix<1000> !transform(/10.0); Mode: Boolean; }
!structure HudFrame { Wrench: Wrench; Oxygen: Oxygen; Note: ResizableString; Seq: Radix<10000>; }
!transport(Binding, "#hud_subtitle_text_string");
)";
} // namespace
int main() {
    try {
        // ItemSlot transport is today's bus: identical output to language 8 !collection.
        const auto oldBus = Compiler().compileText("bus", R"(!language 8;
!structure D { a: Radix<16>; b: Boolean; s: ItemSlot; } !collection("my_items");
{"root":{"controls":[!use D as d; {"x":{"text":!ref(d.a),"alpha":!ref(d.b)}}]}})");
        const auto newBus = ok(V9 + R"(!structure D { a: Radix<16>; b: Boolean; s: ItemSlot; } !transport(ItemSlot, "my_items");
{"root":{"controls":[!use D as d; {"x":{"text":!ref(d.a),"alpha":!ref(d.b)}}]}})");
        check(oldBus.ok() && oldBus.document == newBus.document, "!transport(ItemSlot, c) equals !collection(c)");
        const auto defaultBus = ok(V9 + R"(!structure D { a: Radix<16>; } {"root":{"controls":[!use D as d;]}})");
        const auto namedDefault = ok(V9 + R"(!structure D { a: Radix<16>; } !transport(ItemSlot);
{"root":{"controls":[!use D as d;]}})");
        check(defaultBus.document == namedDefault.document, "!transport(ItemSlot) keeps the default collection");
        check(defaultBus.document.dump().find("container_items") != std::string::npos, "Default collection");
        const auto layoutBus = ok(V9 + R"(!structure D { a: Radix<16>; } !transport(ItemSlot, "c");
{"root":{"controls":[!use D as d;]}})");
        check(layoutBus.layout["instances"]["root/d"]["fields"]["a"]["collection_name"] == "c", "Collection layout");

        // Frame layout.
        const auto frame = ok(V9 + Frame + R"(!compiler_assert(!validate(HudFrame));
!compiler_assert(!sizeof<HudFrame> = 49, "fixed size");
{"namespace":"hud","root":{"type":"panel","controls":[!use HudFrame as frame;
 {"a":{"type":"label","text":!ref(frame.Wrench.Rows[1].Label),"property_bag":{"#c":!ref(frame.Wrench.Rows[0].Code),
   "#l":!ref(frame.Oxygen.Level),"#m":!ref(frame.Oxygen.Mode),"#p":!ref(frame.Oxygen.present),"#t":!ref(frame.Wrench.Title),
   "#n":!ref(frame.Note),"#s":!ref(frame.Seq)}}}]}}
!emitlayout(frame) to "layout.json";)");
        const auto& layout = frame.layout["structures"]["HudFrame"]["frame"];
        check(layout["header"].get<std::string>().size() == 17 && layout["header"].get<std::string>().starts_with("jsonuictv1:"),
              "Header carries version and five hash digits");
        check(layout["fixed_size"] == 49, "Fixed size: header 17 + Wrench 2+2+2+8+1 + Oxygen 2+3+1+1 + Note 3 + Seq 2+4+1");
        check(layout["heap"] == Json({"Wrench.Rows[0].Label", "Wrench.Rows[1].Label", "Note"}), "Heap in declaration order");
        check(layout["heap_length_width"] == 5, "Heap length width counts the budget");
        check(layout["fields"]["Wrench.Title"]["width"] == 8 && layout["fields"]["Oxygen.Level"]["width"] == 3 &&
                  layout["fields"]["Oxygen.Mode"]["width"] == 1 && layout["fields"]["Seq"]["width"] == 4,
              "Field widths: digits of N-1, 3 + N for constant strings");
        check(layout["sections"][0]["offset"] == 17 && layout["sections"][1]["offset"] == 32 &&
                  layout["sections"][3]["end"] == 49,
              "Sections are contiguous");
        check(frame.layout["instances"]["root/frame"]["frame"] == layout, "Instance carries the frame layout");
        check(frame.artifacts.size() == 1 && frame.artifacts[0].content["instances"]["root/frame"]["transport"] == "Binding",
              "Emitted layout");
        const auto& root = find(frame.document, "frame");
        const auto latch = find(root, "__jx_frame_latch");
        check(latch["bindings"].size() == 3 && latch["bindings"][1]["binding_name_override"] == "#preserved_text" &&
                  latch["bindings"][1]["binding_condition"] == "visibility_changed",
              "The latch keeps the HUD's preserved-text pattern");
        check(latch["bindings"][2]["source_property_name"].get<std::string>().find(layout["header"].get<std::string>()) !=
                  std::string::npos,
              "The latch matches the whole header");
        size_t sections = 0, walker = 0;
        for (const auto& binding : root["bindings"]) {
            const auto target = binding["target_property_name"].get<std::string>();
            sections += target.starts_with("#__jxf_");
            walker += target.starts_with("#__jxh");
        }
        check(sections == 4 && walker == 1 + 5 * 3, "One slice per section, five bindings per heap entry");
        const auto& consumer = find(frame.document, "a");
        for (const auto& binding : consumer["bindings"]) {
            const auto expression = binding["source_property_name"].get<std::string>();
            if (expression.find("%.") != std::string::npos)
                check(expression.starts_with("(('%.") && expression.find(") - ('%.") != std::string::npos,
                      "Consumer slices stay in the confirmed parenthesized form: " + expression);
        }
        check(consumer["property_bag"].dump().find("#__jxr_") != std::string::npos, "Transforms decode raw digits first");

        // The same frame through optimizations off.
        const auto plain = ok(V9 + "!compiler optimize disable;\n" + Frame +
                              R"({"namespace":"hud","root":{"controls":[!use HudFrame as frame;
 {"a":{"type":"label","text":!ref(frame.Note)}}]}})");
        check(find(plain.document, "frame") == find(ok(V9 + Frame + R"({"namespace":"hud","root":{"controls":[!use HudFrame as frame;
 {"a":{"type":"label","text":!ref(frame.Note)}}]}})").document, "frame"),
              "Optimizations never touch the frame control");

        // Hash changes with the layout, not with unrelated source.
        const auto hashOf = [](const Result& result) {
            return result.layout["structures"]["HudFrame"]["frame"]["layout_hash"].get<std::string>();
        };
        const auto base = ok(V9 + Frame + "{}");
        check(hashOf(base) == hashOf(ok(V9 + "\n// comment\n" + Frame + R"({"x":{}})")), "Stable hash");
        auto widened = Frame;
        widened.replace(widened.find("Radix<10000>"), 12, "Radix<100000>");
        check(hashOf(base) != hashOf(ok(V9 + widened + "{}")), "Layout change changes the hash");
        auto renamed = Frame;
        renamed.replace(renamed.find("#hud_subtitle_text_string"), 25, "#hud_title_text_string");
        check(hashOf(base) != hashOf(ok(V9 + renamed + "{}")), "Binding change changes the hash");

        // Cross-file consumers through Instance parameters.
        const auto cross = ok(V9 + R"(!import { HudFrame } from "frame.jsonui"; !import { panel } from "panel.jsonui";
{"namespace":"hud","root":{"controls":[!use HudFrame as frame; {"p@panels.panel<frame>":{}}]}})");
        check(find(cross.document, "p")["$jx_instance_F"] == "frame", "Frame instance passed by name");
        const auto panel = Compiler(options()).compileText("panel.jsonui", library.at("panel.jsonui"));
        check(panel.ok() && panel.document["panel"].dump().find("$jx_instance_F") != std::string::npos &&
                  panel.document["panel"].dump().find("#__jxf_Main") != std::string::npos &&
                  panel.document["panel"].dump().find("#__jxh_t0") != std::string::npos,
              "A frame consumer compiles in its own file against the section and heap names");

        // Validation.
        error(V9 + R"(!structure Big { a: ConstantString<32760>; b: ResizableString<10>; } !transport(Binding, "#b");
!compiler_assert(!validate(Big)); {})",
              "!validate(Big) failed: fixed size");
        error(V9 + R"(!structure Heavy { a: ResizableString<20000>; b: ResizableString<20000>; } !transport(Binding, "#b");
!compiler_assert(!validate(Heavy)); {})",
              "worst-case frame");
        ok(V9 + R"(!structure Open { a: ResizableString; b: ResizableString; } !transport(Binding, "#b");
!compiler_assert(!validate(Open)); {})");
        error(V9 + R"(!structure D { a: Radix<4>; } !compiler_assert(!validate(D)); {})",
              "!validate takes a Binding transport structure");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(Binding, "#b"); {"x":{"visible":!expr(!validate(D))}})",
              "only valid in !compiler_assert");

        // Rules.
        error(V9 + R"(!structure D { a: Radix<4>; } !collection("x"); {})", "Language 9 replaces !collection");
        error(V9 + R"(!structure D { a: ItemSlot; } !transport(Binding, "#b"); {})", "ItemSlot fields cannot travel");
        error(V9 + R"(!structure D { a: Radix<4>, collection("x"); } !transport(Binding, "#b"); {})",
              "modifiers do not apply to a Binding transport");
        error(V9 + R"(!structure D { a: Radix<4>, scope(global); } !transport(Binding, "#b"); {})",
              "modifiers do not apply to a Binding transport");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(Binding, "#b") !aggressive; {})", "Packing modifiers");
        error(V9 + R"(!structure D { a: ConstantString<4>; } !transport(ItemSlot); {})", "Text fields need !transport(Binding");
        error(V9 + R"(!structure D { a: ConstantString<4>; } {"r":{"controls":[!use D as d;]}})", "has text fields");
        error(V9 + R"(!structure S { a: ConstantString<4>; } !structure D { s: S; } !transport(ItemSlot); {})",
              "Text fields need !transport(Binding");
        error(V9 + R"(!structure F { a: Radix<4>; } !transport(Binding, "#b"); !structure G { f: F; } {})",
              "whole frame");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(Binding, "b"); {})", "global binding name");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(Binding); {})", "Expected ','");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(Collection, "x"); {})", "ItemSlot or Binding");
        error(V9 + R"(!structure D { a: Radix<4>; } !transport(ItemSlot) !transport(ItemSlot); {})", "Duplicate !transport");
        error(V9 + R"(!structure D { a: ConstantString; } {})", "needs its byte count");
        error(V9 + R"(!structure D { a: ConstantString<0>; } {})", "byte count must be in");
        error(V9 + R"(!structure D { a: ResizableString<40000>; } {})", "byte count must be in");
        error(V9 + R"(!structure ResizableString { a: Radix<2>; } {})", "Reserved type name");
        error(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f at(3);]}})", "no slot allocation");
        error(V9 + Frame + R"({"r":{"controls":[!packgroup g [!use HudFrame as f];]}})", "cannot join a pack group");
        error(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f; {"x":{"property_bag":{"#i":!indexof(!ref(f.Seq))}}}]}})",
              "no collection slot");
        error(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f; {"x":{"text":!ref(f.Oxygen.Level.present)}}]}})",
              "presence belongs to a section");
        error(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f; {"x":{"text":!ref(f.Missing)}}]}})", "Unknown member");
        for (const auto* type : {"ConstantString<4>", "ResizableString"})
            error("!language 8;\n!structure D { a: " + std::string(type) + "; } {}", "requires !language 9");
        error("!language 8;\n!structure D { a: Radix<4>; } !transport(ItemSlot); {}", "requires !language 9");
        check(Compiler().compileText("v8", "!language 8;\n!structure D { a: Radix<4>; } !collection(\"x\"); {}").ok(),
              "Language 8 keeps !collection");

        // Language 10 packets.
        const std::string V10 = "!language 10;\n";
        const std::string select = V10 + R"jx(
!compiler optimize disable;
!enum PanelType : Radix<8> { Pump = 5; Compressor = 2; }
!const Array<PanelType> PANELS = !reflect<PanelType>::elements_ordered;
{"namespace":"test",
!select_group<PanelType> PanelControlSelect !templated_as<... A> [
    !select_as<PanelType::Compressor>
    !template<String Text, PanelType Level>
    "compressor<A>": {"type":"panel","name":Text,"layer":Level},
    !select_as<PanelType::Pump>
    !template<... T>
    "pump<A>": {"type":"panel","name":T[0],"layer":T[1],"count":!length(T)}
];
"root":{"type":"panel","count":!length(PANELS),"controls":[
    !for type in PANELS {
        !insert_control(!select_from<PanelControlSelect, "a,b", type>(type))
    }
]}})jx";
        const auto panels = ok(select);
        const auto& instances = panels.document.at("root").at("controls");
        check(instances.size() == 2 && panels.document.at("root").at("count") == 2 &&
                  instances[0].begin().key().starts_with("pump@test.") &&
                  instances[1].begin().key().starts_with("compressor@test."),
              "Reflected enum values preserve declaration order regardless of name, value or group order");
        const auto& pump = panels.document.at(instances[0].begin().key().substr(std::string("pump@test.").size()));
        const auto& compressor = panels.document.at(instances[1].begin().key().substr(std::string("compressor@test.").size()));
        check(pump.at("name") == "a,b" && pump.at("layer") == 5 && pump.at("count") == 2 &&
                  compressor.at("layer") == 2 && compressor.at("name") == "a,b" &&
                  panels.document.dump().find("bindings") == std::string::npos,
              "A pack or a typed template receives the selection arguments without runtime selection bindings");
        const auto inlineGroup = ok(V10 + R"jx(
!enum Mode : Radix<4> { Off; On; }
!structure Data { State: Mode; } !transport(Binding, "#title");
{"namespace":"test","root":{"controls":[{"owner":{"controls":[!use Data as p;
    !for type in !reflect<Mode>::elements_ordered {
        !insert_control(!select_from<Panels, p>(type))
    }
]}}]},
!select_group<Mode> Panels !templated_as<... A> [
    !select_as<Mode::Off> !template<Instance<Data> F> "off<A>": {"visible":!expr(!ref(F.State) = Mode::Off)},
    !select_as<Mode::On> !template<Instance<Data> F> "on<A>": {"visible":!expr(!ref(F.State) = Mode::On)}
];
})jx");
        check(find(inlineGroup.document, "off")["$jx_instance_F"] == "owner" &&
                  find(inlineGroup.document, "on")["$jx_instance_F"] == "owner",
              "Root selection declarations can follow uses and forward ancestor instances");
        const std::string choices = V10 + R"jx(
!enum Mode : Radix<4> { Off; On; }
!enum Other : Radix<4> { Off; }
{!select_group<Mode> Choices [!select_as<Mode::Off> "off":{"type":"panel"}];
)jx";
        const auto pick = [&](const std::string& arg) {
            return choices + R"jx("root":{"controls":[!insert_control(!select_from<Choices>()jx" + arg + "))]}}";
        };
        check(ok(pick("Mode::Off")).document.at("root").at("controls").size() == 1,
              "A single selector can instantiate a control without arguments");
        error(pick("Other::Off"), "static member of Mode");
        error(pick("Mode::On"), "No selection");
        error(choices + R"jx("root":{"controls":[!for v in !reflect<Other>::elements_ordered {
            !insert_control(!select_from<Choices>(v))
        }]}})jx", "static member of Mode");
        error(choices + R"jx(!select_group<Mode> Bad [
            !select_as<Mode::On> "a":{}, !select_as<Mode::On> "b":{}
        ]; })jx", "Duplicate selection");
        error(choices + R"jx(!select_group<Mode> Bad !templated_as<... Args> [
            !select_as<Mode::On> !template<... T> "x<Wrong>":{}
        ]; })jx", "must forward <Args>");
        error(V9 + "!select_group<Mode> X []; {}", "requires !language 10");
        error(V10 + "!enum Mode : Radix<2> { A; B; } !select_group<Mode> X []; {}", "inside the document root");
        error(V10 + R"(!enum Mode : Radix<2> { A; B; } {"nested":{!select_group<Mode> X [];}})",
              "belong at the document root");
        const auto quoted = ok(V10 + R"jx(
!compiler optimize disable;
{
    !template<String Text>
    "caption": { "text": Text },
    "a@caption<'pump_panel'>": {},
    "b@caption<\"pump_panel\">": {},
    "c@caption<'A, B > C'>": {},
    "d@caption<'it\\'s \"ready\"'>": {}
})jx");
        const auto captions = quoted.document.dump();
        check(captions.find("pump_panel") != std::string::npos &&
                  captions.find("A, B > C") != std::string::npos &&
                  captions.find(R"(it's \"ready\")") != std::string::npos,
              "Single-quoted key arguments preserve commas, angle brackets and escapes");
        const auto packet = ok(V10 + Frame + R"(!compiler_assert(!validate(HudFrame));
{"namespace":"hud","root":{"type":"panel","controls":[{"holder":{"type":"panel","controls":[!use HudFrame as p;
 {"a":{"type":"label","text":!ref(p.Wrench.Rows[1].Label),"property_bag":{"#c":!ref(p.Wrench.Rows[0].Code),
   "#t":!ref(p.Wrench.Title),"#n":!ref(p.Note),"#len":!length(!ref(p.Note)),"#bytes":!byte_length(!ref(p.Note)),
   "#max":!max_length(!ref(p.Wrench.Title)),"#rows":!length(!ref(p.Wrench.Rows)),"#heap":!heap_size(p),
   "#e":!expr(!length(!ref(p.Wrench.Rows[0].Label)) + !max_length(!ref(p.Wrench.Rows[0].Label)))}}}]}}]}})");
        const auto& packetLayout = packet.layout["structures"]["HudFrame"]["packet"];
        const auto header = packetLayout["header"].get<std::string>();
        check(header.size() == 19 && header.starts_with("JSONUIC/10/") && header.ends_with("/5:"),
              "Packet header carries the language, hash and address width");
        check(packetLayout["address_width"] == 5 && packetLayout["heap_size_offset"] == 19,
              "An unbounded string sizes addresses for the ceiling");
        check(packetLayout["strings"] == Json({"Wrench.Rows[0].Label", "Wrench.Rows[1].Label", "Wrench.Title", "Note"}),
              "Every string type lives in the heap");
        check(packetLayout["fields"]["Wrench.Title"]["width"] == 10 && packetLayout["fields"]["Note"]["width"] == 15,
              "ConstantString keeps offset and characters; ResizableString adds its end");
        check(!packet.layout["structures"]["HudFrame"].contains("frame"), "Packets replace the language 9 frame");
        const auto& packetRoot = find(packet.document, "p");
        check(packetRoot["bindings"][1]["source_property_name"].get<std::string>().find(
                  "('%.19s' * #hud_subtitle_text_string) = '" + header + "'") != std::string::npos,
              "Latch compares the packet header");
        check(std::all_of(packetRoot["bindings"].begin() + 3, packetRoot["bindings"].end(),
                          [](const Json& b) { return b["binding_condition"] == "visibility_changed"; }) &&
                  !packetRoot.contains("controls") &&
                  packetRoot["bindings"][2]["binding_name_override"] == "#preserved_text" &&
                  packetRoot["bindings"][4]["target_property_name"] == "#__jxp",
              "The instance control is the original latch; packet-wide decoding runs only when a packet arrives");
        const auto& packetConsumer = find(packet.document, "a");
        check(std::all_of(packetConsumer["bindings"].begin(), packetConsumer["bindings"].end(),
                          [](const Json& b) {
                              return !b.contains("source_control_name") ||
                                     (b["source_control_name"] == "holder" && b["resolve_ancestor_scope"] == true);
                          }),
              "Packet consumers read the declaring control, an ancestor, with ancestor scope");
        const auto& packetOwner = find(packet.document, "holder");
        check(packetOwner["bindings"].size() > 0 &&
                  std::all_of(packetOwner["bindings"].begin(), packetOwner["bindings"].end(),
                              [](const Json& b) {
                                  return b["source_control_name"] == "p" && !b.contains("resolve_ancestor_scope") &&
                                         !b.contains("resolve_sibling_scope");
                              }),
              "The declaring control relays the decoded packet from the !use control below it");
        error(V10 + Frame + R"({"namespace":"hud","root":{"type":"panel","controls":[
 {"holder":{"type":"panel","controls":[!use HudFrame as p;]}},{"other":{"type":"label","text":!ref(p.Note)}}]}})",
              "must sit under the control that declares its !use");
        error(V10 + Frame + R"({"namespace":"hud","root":{"type":"panel","controls":[!use HudFrame as p;]}})",
              "inside a named child control");
        check(packetConsumer["property_bag"]["#max"] == 5 && packetConsumer["property_bag"]["#rows"] == 2,
              "!max_length and array !length fold at compile time");
        const auto packetText = packetConsumer.dump();
        check(packetText.find("#__jxhs") != std::string::npos && packetText.find("#__jxc_") == std::string::npos &&
                  packetText.find("- 3)") != std::string::npos &&
                  std::any_of(packetConsumer["bindings"].begin(), packetConsumer["bindings"].end(), [](const Json& b) {
                      return b.value("target_property_name", "") == "#len" &&
                             b.value("source_property_name", "").find("* #__jxf_") != std::string::npos;
                  }),
              "!heap_size, !length and !byte_length read the packet control");
        const auto placed = ok(V10 + R"(
!structure Row { Kind: Radix<10>; Icon: ResizableString; }
!structure D { Temperature: Radix<10>; Solo: Radix<100>; Title: ResizableString; Rows: ResizableArray<Row, 8>; }
!structure P { Frame: D; } !transport(Binding, "#hud_title_text_string");
{"root":{"controls":[{"owner":{"controls":[!use P as p;
  {"group":{"type":"panel","controls":[
    {"left":{"type":"label","text":!ref(p.Frame.Title),"property_bag":{"#a":!ref(p.Frame.Temperature)}}},
    {"right":{"type":"label","text":!ref(p.Frame.Title),"property_bag":{"#b":!ref(p.Frame.Temperature),"#c":!ref(p.Frame.Solo)}}}
  ]}},
  {"row":{"type":"panel","property_bag":{
    "#one":!ref(p.Frame.Rows[!ref(this.property.index)].Kind),
    "#two":!ref(p.Frame.Rows[!ref(this.property.index)].Kind),
    "#size":!byte_length(!ref(p.Frame.Rows[!ref(this.property.index)].Icon)),
    "#different":!ref(p.Frame.Rows[!ref(this.property.other)].Kind)
  }}}
]}}]}})");
        const auto countReads = [](const Json& node, const std::string& token) {
            const auto bindings = node.value("bindings", Json::array());
            return std::count_if(bindings.begin(), bindings.end(), [&](const Json& b) {
                return b.value("source_property_name", "").find(token) != std::string::npos;
            });
        };
        const auto& group = find(placed.document, "group");
        const auto& right = find(placed.document, "right");
        check(countReads(group, "* #__jxf_Frame") == 2 && countReads(group, "* #__jxp") == 1,
              "Shared temperature and title decode once at the nearest common panel");
        check(countReads(right, "* #__jxf_Frame") == 1 && countReads(right, "* #__jxp") == 0 &&
                  countReads(find(placed.document, "left"), "* #__jxf_Frame") == 0,
              "A single consumer decodes directly");
        const auto& row = find(placed.document, "row");
        check(countReads(row, "* #__jxp") == 2 && countReads(row, "* #__jxrow_") == 4,
              "Separate row records per index, one kind decode and no heap read for byte length");
        check(placed.document.dump().find("#__jxrc_") == std::string::npos &&
                  placed.document.dump().find("#__jxc_") == std::string::npos,
              "No unused character count reads");
        const std::string slots = R"jx(!language 10;
!compiler optimize trees disable;
!structure LiquidRow { Text: ResizableString; Red: Radix<256>; }
!structure Inspect { Liquids: ResizableArray<LiquidRow, 11>; }
!structure Packet { Frame: Inspect; } !transport(Binding, "#hud_title_text_string");
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;
!for i in range(!max_length(Inspect.Liquids)) {
 "slot_${i}":{"type":"panel","visible":!ref(p.Frame.Liquids[i].present),"enabled":!ref(p.Frame.Liquids[i].present),
 "controls":[{"label":{"type":"label","text":!ref(p.Frame.Liquids[i].Text)}},{"tint":{"type":"image","alpha":!expr(!ref(p.Frame.Liquids[i].Red) / 255.0)}}]}
}
]}}]}}
)jx";
        const auto fixed = ok(slots);
        const auto& slotOwner = find(fixed.document, "owner");
        const auto& tenth = find(fixed.document, "slot_9");
        check(slotOwner["controls"].size() == 12 && countReads(slotOwner, " > 9)") == 1 &&
                  countReads(slotOwner, " > 10)") == 1,
              "The compile-time maximum reserves all slots, and a tenth entry requires count > 9");
        check(tenth.dump().find("#__jxp") == std::string::npos &&
                  tenth.dump().find("#__jxdata_") != std::string::npos &&
                  tenth.dump().find("#__jxrecord_") != std::string::npos &&
                  tenth.dump().find("#enabled") != std::string::npos && tenth.dump().find("#visible") != std::string::npos,
              "Only gated sources reach a static row and its children");
        check(countReads(slotOwner, "* #__jxp)") == 1,
              "Only the first packet gate watches the raw packet");
        check(countReads(tenth, "#__jxlive_") == 2 && tenth.dump().find("#__jxshared_") == std::string::npos,
              "Both switches read the existing presence test directly");
        const auto sparse = ok(V10 + R"jx(
!structure Row { Text: ResizableString; }
!structure Details { Rows: ResizableArray<Row, 12>; }
!structure Hud { Main: Details; } !transport(Binding, "#hud_title_text_string");
{"root":{"controls":[{"owner":{"controls":[!use Hud as p;
 {"a":{"text":!ref(p.Main.Rows[10].Text)}},{"b":{"visible":!ref(p.Main.Rows[3].present)}},
 {"c":{"text":!ref(p.Main.Rows[2].Text)}},{"d":{"text":!ref(p.Main.Rows[7].Text)}},
 {"e":{"text":!ref(p.Main.Rows[5].Text)}}
]}}]}})jx");
        std::vector<std::string> gates;
        for (const auto& b : find(sparse.document, "owner").at("bindings")) {
            const auto name = b.value("target_property_name", "");
            if (!name.starts_with("#__jxdata_"))
                continue;
            const auto parent = gates.empty() ? "#__jxp" : gates[(gates.size() - 1) / 2];
            check(b.at("source_property_name").get<std::string>().ends_with("* " + parent + ")"),
                  "Sparse slot relays branch by record rank and skip presence-only slots");
            gates.push_back(name);
        }
        check(gates.size() == 4 && gates[0].ends_with("_2") && gates[1].ends_with("_5") &&
                  gates[2].ends_with("_7") && gates[3].ends_with("_10"),
              "Only record readers get heap gates, sorted by slot index");
        const auto isolated = ok(V10 + R"jx(
!structure Row { Text: ResizableString; }
!structure Details { Title: ConstantString<8>; Rows: ResizableArray<Row, 2>; }
!structure Hud { Main: Details; Notice: ResizableString; Air: Radix<10>; }
!transport(Binding, "#hud_title_text_string", FrameHeaps);
!compiler_assert(!validate(Hud));
{"root":{"controls":[{"owner":{"controls":[!use Hud as p;
 {"title":{"text":!ref(p.Main.Title)}},{"notice":{"text":!ref(p.Notice)}},
 {"slot":{"text":!ref(p.Main.Rows[0].Text)}},
 {"dynamic":{"text":!ref(p.Main.Rows[!ref(this.property.index)].Text)}}
]}}]}})jx");
        const auto& split = isolated.layout["structures"]["Hud"]["packet"];
        check(split["heap_size_offset"] == 20 && split["heap_prefix"] == "JSONUIC/" &&
                  split["frames"][0]["directory_at"] == 25 && split["frames"][2]["directory_at"] == 65 &&
                  split["frames"][0]["offset"] == 87 && split["frames"][1]["offset"] == split["frames"][0]["end"] &&
                  split["heap_start"] == split["frames"][2]["end"].get<int>() + 2,
              "The directory precedes contiguous fixed frames and separate heaps");
        const auto& holder = find(isolated.document, "owner");
        check(countReads(holder, "#__jxp") == 0 && countReads(holder, "* #__jxheap_Main") == 1 &&
                  holder.dump().find("#__jxheap_Air") == std::string::npos,
              "Static slots only watch their frame heap and numeric frames have no heap decoder");
        for (const std::string name : {"title", "notice", "dynamic"}) {
            const auto& child = find(isolated.document, name);
            check(countReads(child, "#__jxp") == 0 &&
                      countReads(child, name == "notice" ? "#__jxheap_Notice" : "#__jxheap_Main") > 0,
                  "A text or dynamically indexed row only reads its own frame heap");
        }
        error(V10 + R"jx(!structure P { Text: ResizableString; } !transport(Binding, "#x", Unknown); {})jx",
              "Expected FrameHeaps");
        auto separate = slots;
        separate.insert(separate.find("!structure"), "!compiler optimize decoders disable;\n");
        const auto unmerged = ok(separate);
        check(find(unmerged.document, "slot_9").dump().find("#__jxo_") != std::string::npos &&
                  tenth.dump().find("#__jxo_") == std::string::npos,
              "Disabling decoder optimization keeps separate string address bindings");
        auto pastEnd = slots;
        pastEnd.replace(pastEnd.find("!max_length(Inspect.Liquids)"), std::string("!max_length(Inspect.Liquids)").size(), "12");
        error(pastEnd, "ResizableArray index out of bounds");
        const auto reflected = ok(R"jx(!language 10;
!structure Label { Text: ResizableString; }
!structure Heat !inherit(Label) { Temperature: Radix<100>; }
!structure Machine { Title: Label; }
!structure Cooler !inherit Machine { Tank: Heat; }
!structure Oven !inherit(Cooler) { Output: Label; }
!structure Props { Bits: Array<Boolean, 4>; }
!structure Timed !inherit(Heat) { Elapsed: Radix<10>; }
!structure Readings { Title: Label; Enabled: Boolean; Temp: Heat; Time: Timed; Style: Props; }
!const TYPES = !reflect(Machine).derived;
!const N = !length(TYPES);
!const ITEMS = ["tank","valve","boiler"];
!const WORD = "a🔧é";
!structure Packet { Cooler: Cooler; Oven: Oven; } !transport(Binding, "#hud_title_text_string");
{"namespace":"x",
 !template<String Name> "Label": {"type":"label","text":Name},
 !template<String Name> "Heat": {"type":"label","text":Name},
 "root":{"type":"panel","size":[!length(Props.Bits),!length(WORD)],
 "controls":[{"owner":{"type":"panel","controls":[!use Packet as p;
 !for machine in TYPES {"panel_${machine.name}":{"type":"panel","count":!length(machine.fields),"controls":[
   !for field in machine.fields {"${field.name}@x.${field.type}<\"${field.name}\">":{"property_bag":{"#line":!ref(p.!name(machine.name).!name(field.name).Text)}}}
 ]}}]}}]},
 "proof":{"lines":!length(!reflect(Readings).fields(Label)),
 "start":!reflect(Readings).fields(Label).first_index(Heat),
 "absent":!reflect(Readings).fields(Label).first_index(Props),
 "hot":[!for field in !reflect(Readings).fields(Heat) {"name":field.name,"pos":field.position}],
 "item":ITEMS[2],"names":[!for item in ITEMS {"name":item}],"count":N,"field":!reflect(Oven).fields[1].type,"empty":[!for m in !reflect(Oven).derived {"name":m.name}]}}
)jx");
        const auto& proof = reflected.document.at("proof");
        check(proof["lines"] == 3 && proof["start"] == 1 && proof["absent"] == -1 &&
                  proof["hot"][0]["pos"] == 0 && proof["hot"].size() == 2 && proof["hot"][1]["name"] == "Time",
              "Filter reflected properties by exact or transitive structure type before counting rows");
        error(V10 + R"(!structure A {} {"test":!length(!reflect(A).fields(Unknown))})", "Unknown reflected field base");
        check(proof["count"] == 2 && proof["empty"].empty() && proof["field"] == "Heat" &&
                  proof["item"] == "boiler" && proof["names"][1]["name"] == "valve",
              "Reflect transitive descendants, ordered inherited fields and static arrays");
        check(find(reflected.document, "panel_Cooler")["count"] == 2 &&
                  find(reflected.document, "panel_Oven")["count"] == 3 &&
                  reflected.document["root"]["size"] == Json({4, 3}),
              "Reflected panel controls, fixed array length and Unicode code points");
        check(reflected.layout["structures"]["Packet"]["packet"]["fields"].contains("Oven.Tank.Temperature"),
              "Inherited nested packet leaves are addressable");
        error(V10 + "!structure A { X: Boolean; } !structure B !inherit A { X: Boolean; } {}", "Duplicate member");
        error(V10 + "!structure Bad !inherit Unknown {} {}", "Unknown base structure");
        error(V10 + R"({"proof":!reflect(Missing)})", "Unknown structure");
        error(V10 + R"(!const A = ["x"]; {"proof":A[1]})", "out of bounds");
        error(V10 + R"(!structure T { N: Boolean; } {"proof":!reflect(T).unknown})", "Unknown static member");
        const std::string variants = R"jx(!language 10;
!enum Kind : Radix<3> { None = 0; Boiler = 2; Pump = 1; }
!structure Base { Type: Kind; }
!structure Boiler !inherit(Base) { Temperature: Radix<1000>; Text: ResizableString; }
!structure Pump !inherit(Base) { Flow: Boolean; }
!structure Packet { Frame: Variant<Base>; } !transport(Binding, "#hud_title_text_string");
!structure Other { Wrong: Boolean; }
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;
 !for item in !reflect(Base).derived {"panel_${item.name}":{"type":"panel","count":!length(item.own_fields),"visible":!expr(!ref(p.Frame.Type) = Kind.!name(item.name))}},
 {"group":{"type":"panel","controls":[
    {"left":{"type":"label","text":!ref(p.Frame.!cast(Boiler).Text),"property_bag":{"#a":!ref(p.Frame.!cast(Boiler).Temperature)}}},
    {"right":{"type":"label","property_bag":{"#b":!ref(p.Frame.!cast(Boiler).Temperature)}}}
 ]}}
]}}]}}
)jx";
        const auto selected = ok(variants);
        const auto& variantLayout = selected.layout.at("structures").at("Packet").at("packet").at("fields");
        check(variantLayout.size() == 2 && variantLayout["Frame.Payload"]["variants"]["Boiler"]["stride"] == 18 &&
                  variantLayout["Frame.Payload"]["variants"]["Pump"]["stride"] == 1 &&
                  find(selected.document, "panel_Boiler")["count"] == 2,
              "A single tag and payload select different record layouts without repeating the inherited tag");
        check(countReads(find(selected.document, "p"), "* #__jxf_Frame") == 2 &&
                  countReads(find(selected.document, "group"), "* #__jxv_") == 1 &&
                  countReads(find(selected.document, "right"), "* #__jxv_") == 0 &&
                  countReads(find(selected.document, "left"), "* #__jxv_") == 1,
              "Read the tag and pointers once, share cast temperature, keep text local");
        auto records = variants;
        records.insert(records.find(");", records.find("!transport")), ", FrameRecords");
        const auto tx = ok(records);
        const auto& recordLayout = tx.layout["structures"]["Packet"]["packet"];
        const auto& payload = recordLayout["fields"]["Frame.Payload"];
        check(recordLayout["frame_records"] && recordLayout["strings"].empty() && payload["kind"] == "variant" &&
                  payload["tag_field"] == "Frame.Type" && payload["width"] == 0 && payload["relative_offset"] == 3 &&
                  payload["variants"]["Boiler"]["stride"] == 18 && recordLayout["frames"][0]["width"] == 4,
              "FrameRecords stores one tag followed by a variable record before the closing bracket");
        const auto recordLatch = find(tx.document, "p").dump();
        check(recordLatch.find("#__jxdata_") == std::string::npos && recordLatch.find("#__jxheap_") == std::string::npos &&
                  countReads(find(tx.document, "group"), "* #__jxv_") == 1,
              "Record casts share their common field and read one frame view");
        check(!recordLayout.contains("heap_prefix") && !recordLayout.contains("heap_start") &&
                  !recordLayout["frames"][0].contains("end_at") && recordLayout["frames"][0]["offset"] == 27 &&
                  recordLatch.find("(#__jxp - ('%.27s' * #__jxp))") != std::string::npos,
              "A single frame takes the rest of the packet without directory boundaries");
        std::string kinds, layouts;
        for (int i = 1; i <= 10; ++i) {
            const auto name = "Case" + std::to_string(i);
            kinds += name + " = " + std::to_string(i) + "; ";
            layouts += "!structure " + name + " !inherit(Base) { Value: Boolean; } ";
        }
        const auto many = ok(V10 + "!enum Kind : Radix<11> { None = 0; " + kinds +
                             "} !structure Base { Type: Kind; } " + layouts + R"jx(
!structure Packet { Frame: Variant<Base>; } !transport(Binding, "#hud_title_text_string", FrameRecords);
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;]}}]}})jx");
        const auto& recordSelectors = find(many.document, "p");
        int selectors = 0;
        for (const auto& b : recordSelectors["bindings"]) {
            const auto target = b.value("target_property_name", "");
            if (!target.starts_with("#__jxv_"))
                continue;
            ++selectors;
            const auto id = std::to_string(selectors);
            const auto prefix = selectors < 10 ? "[10" + id : "[1" + id;
            check(target.ends_with("_Case" + id) &&
                      b.at("source_property_name") == "(('%.' + (('%.4s' * #__jxf_Frame = '" + prefix +
                          "') * 99999) + 's') * #__jxf_Frame)" &&
                      b.at("binding_condition") == "visibility_changed",
                  "Select from the frame alone, including zero padding and presence");
        }
        check(selectors == 10 && recordSelectors.dump().find("#__jxbranch_") == std::string::npos,
              "One selector per case without intermediate range filters");
        const auto nested = ok(V10 + R"jx(
!enum Kind : Radix<2> { None = 0; Pump = 1; }
!structure Base { Type: Kind; }
!structure Pump !inherit(Base) { Pressure: Boolean; }
!structure Row { Text: ResizableString; Level: Boolean; }
!structure Main { Active: Boolean; Machine: Variant<Base>; Rows: ResizableArray<Row, 3>; }
!structure Packet { Frame: Main; } !transport(Binding, "#hud_title_text_string", FrameRecords);
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;
 {"label":{"text":!ref(p.Frame.Rows[1].Text)}},
 {"level":{"property_bag":{"#n":!ref(p.Frame.Rows[2].Level)}}}
]}}]}})jx");
        const auto& rowOwner = find(nested.document, "owner");
        const auto& rowLabel = find(nested.document, "label");
        check(countReads(find(nested.document, "p"), "+ 0) = 1) * 99999") == 1,
              "A non-leading tag is compared at its position within the same frame");
        check(countReads(rowOwner, "#__jxoffset_") == 0 && countReads(rowOwner, " + 32) + 's'") == 2 &&
                  countReads(rowOwner, " + #__jxdata_") == 1 && countReads(rowOwner, "#__jxlive_") == 0,
              "Static slots read their own count and address and append the frame only for text");
        check(countReads(rowLabel, "#__jxrecord_") == 1 && countReads(rowLabel, "#__jxdata_") == 0 &&
                  countReads(rowLabel, " + 17)") == 1,
              "Rebase both text pointers past the sentinel and the 16-byte record");
        const auto columns = ok(V10 + R"jx(
!enum Kind : Radix<2> { None; Tank; }
!structure Base { Type: Kind; }
!structure Contents { Types: Array<Radix<30>, 4>; Shares: Array<Radix<101>, 4>; }
!structure Tank !inherit(Base) { Liquid: Contents; Gas: Contents; }
!structure Packet { Frame: Variant<Base>; Flags: Array<Boolean, 3>; } !transport(Binding, "#title", FrameRecords);
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;
 {"reads":{"property_bag":{
    "#a":!ref(p.Frame.!cast(Tank).Liquid.Types[1]), "#b":!ref(p.Frame.!cast(Tank).Liquid.Types[2]),
    "#c":!ref(p.Frame.!cast(Tank).Liquid.Types[3]), "#one":!ref(p.Frame.!cast(Tank).Liquid.Shares[1]),
    "#gas":!ref(p.Frame.!cast(Tank).Gas.Types[0]), "#last":!ref(p.Frame.!cast(Tank).Gas.Types[3]),
    "#x":!ref(p.Flags[0]), "#y":!ref(p.Flags[1])
 }}}
]}}]}})jx");
        const auto& columnOwner = find(columns.document, "owner");
        const auto& reads = find(columns.document, "reads");
        check(countReads(columnOwner, "('|' + ") == 3 && countReads(columnOwner, "* #__jxv_Tank") == 2 &&
                  countReads(columnOwner, "'%.11s' * #__jxv_Tank) - ('%.5s'") == 1 &&
                  countReads(reads, "* #__jxv_Tank") == 1,
              "Fixed scalar columns share literal ranges, trim unused edges and leave single reads direct");
        check(countReads(reads, "#__jxcol_") == 7 && countReads(reads, " - '|' + 0)") == 3 &&
                  countReads(reads, "(#__jxcol_") == 3 && countReads(reads, "'%.5s' * #__jxcol_") == 2,
              "First and last cells need one prefix and inner cells decode relative to a unique text marker");
        const std::string diamond = V10 + R"jx(
!enum Mode : Radix<5> { None; Tank; Pump; Basin; }
!structure Base { Type: Mode; }
!structure Row { Text: ResizableString; Tint: Radix<256>; }
!structure Wet !inherit(Base) { Fluid: ResizableArray<Row, 3>; }
!structure Tool !inherit(Base) { Held: Boolean; }
!structure Tank !inherit(Wet) { Pressure: Boolean; }
!structure Pump !inherit(Tool) { Power: Boolean; }
!structure Basin !inherit(Wet, Tool) { Size: Radix<10>; }
!structure Packet { Main: Variant<Base>; } !transport(Binding, "#title", FrameRecords);
{"proof":!reflect(Basin),"root":{"controls":[{"owner":{"controls":[!use Packet as p;
 {"row":{"visible":!ref(p.Main.!cast(Wet).Fluid[1].present),"text":!ref(p.Main.!cast(Wet).Fluid[1].Text)}},
 {"flags":{"property_bag":{"#held":!ref(p.Main.!cast(Tool).Held),
                            "#count":!length(!ref(p.Main.!cast(Wet).Fluid)),
                            "#max":!max_length(!ref(p.Main.!cast(Basin).Fluid))}}}
]}}]}})jx";
        const auto merged = ok(diamond);
        const auto& proofFields = merged.document["proof"]["fields"];
        check(proofFields.size() == 4 && proofFields[0]["owner"] == "Base" &&
                  proofFields[1]["owner"] == "Wet" && proofFields[2]["owner"] == "Tool" &&
                  proofFields[2]["index"] == 2 && proofFields[3]["owner"] == "Basin" &&
                  merged.document["proof"]["own_fields"].size() == 1 && merged.document["proof"]["bases"].size() == 3,
              "Shared declarations appear once in left-to-right order with recomputed field indices");
        const auto& mergedCases = merged.layout["structures"]["Packet"]["packet"]["fields"]["Main.Payload"]["variants"];
        const auto& basin = mergedCases["Basin"];
        check(mergedCases.size() == 3 && basin["stride"] == 12 &&
                  basin["fields"]["Held"]["relative_offset"] == 10 &&
                  basin["fields"]["Fluid"]["stride"] == 18 && basin["fields"]["Fluid"]["max_rows"] == 3 &&
                  mergedCases["Pump"]["stride"] == 2 && !mergedCases["Tank"]["fields"].contains("Held"),
              "Intermediate bases use no tag or record. Only the selected fields take space");
        const auto& owner = find(merged.document, "owner");
        check(countReads(owner, "(#__jxv_Basin + #__jxv_Tank)") == 1 &&
                  countReads(owner, " or ") == 0 &&
                  countReads(find(merged.document, "row"), "#__jxrecord_Fluid_1") == 1,
              "A base cast reuses the selected records once for all inherited array readers");
        const auto repeated = ok(V10 + R"jx(
!enum Mode : Radix<3> { None; Tank; Basin; }
!structure Base { Type: Mode; }
!structure Row { Text: ResizableString; }
!structure Wet !inherit(Base) { Fluid: ResizableArray<Row, 3>; }
!structure Tank !inherit(Wet) {}
!structure Basin !inherit(Wet) {}
!structure Packet { First: Variant<Base>; Second: Variant<Base>; Fluid: ResizableArray<Row, 2>; }
!transport(Binding, "#title", FrameRecords);
{"root":{"controls":[{"owner":{"controls":[!use Packet as p;
 {"a":{"text":!ref(p.First.!cast(Wet).Fluid[0].Text)}},
 {"b":{"text":!ref(p.Second.!cast(Wet).Fluid[0].Text)}},
 {"c":{"text":!ref(p.First.!cast(Tank).Fluid[0].Text)}},
 {"d":{"text":!ref(p.Fluid[0].Text)}}
]}}]}})jx");
        const auto& distinct = find(repeated.document, "owner");
        std::set<std::string> rowTargets, baseSelectors;
        for (const auto& binding : distinct["bindings"]) {
            const auto target = binding.value("target_property_name", "");
            if (target.starts_with("#__jxrecord_"))
                rowTargets.insert(target);
            if (target.starts_with("#__jxbase_"))
                baseSelectors.insert(binding.at("source_property_name").get<std::string>());
        }
        check(rowTargets.size() == 4 && rowTargets.contains("#__jxrecord_Fluid_0") && baseSelectors.size() == 2,
              "Short names keep repeated variant cases, concrete casts and a same-named frame array distinct");
        auto wrong = diamond;
        wrong.replace(wrong.find("Fluid[1]"), 8, "Fluid[3]");
        error(wrong, "out of bounds");
        wrong = diamond;
        wrong.replace(wrong.find(", FrameRecords"), 14, "");
        error(wrong, "requires FrameRecords");
        error(V10 + "!structure A { X: Boolean; } !structure B { X: Boolean; } "
                    "!structure C !inherit(A, B) {} {}", "Ambiguous inherited member");
        const auto adjacent = ok(V10 + R"jx(
!structure Hud { Main: ResizableString; Notice: ResizableString; Air: Radix<10>; }
!transport(Binding, "#hud_title_text_string", FrameRecords);
!compiler_assert(!validate(Hud));
{"root":{"controls":[{"owner":{"controls":[!use Hud as p;
 {"title":{"text":!ref(p.Main)}},{"notice":{"text":!ref(p.Notice)}}]}}]}})jx");
        const auto& directory = adjacent.layout["structures"]["Hud"]["packet"];
        const auto& spans = directory["frames"];
        check(spans[0]["offset"] == 37 && spans[0]["end_at"] == 25 && spans[1]["end_at"] == 30 &&
                  !spans[2].contains("end_at") && spans[2]["end"] == directory["fixed_size"],
              "Three contiguous records need exactly two exclusive ends");
        std::map<std::string, std::string> slices;
        for (const auto& b : find(adjacent.document, "p")["bindings"]) {
            const auto target = b.value("target_property_name", "");
            if (target.starts_with("#__jxf_"))
                slices[target] = b.at("source_property_name");
        }
        check(slices.size() == 3 && slices["#__jxf_Main"].ends_with(" - ('%.37s' * #__jxp))") &&
                  slices["#__jxf_Main"].find("%.35s") == std::string::npos &&
                  slices["#__jxf_Notice"].find("%.35s") != std::string::npos &&
                  slices["#__jxf_Air"].starts_with("(#__jxp - ") && countReads(find(adjacent.document, "owner"), "#__jxp") == 0,
              "Only the latch reads absolute boundaries and slices each record once");
        auto raw = records;
        raw.replace(raw.find("!cast(Boiler).Text"), std::string("!cast(Boiler).Text").size(), "Payload");
        error(raw, "through !cast");
        auto duplicate = records;
        duplicate.insert(duplicate.find("!structure Packet"), "!structure Pair { A: Variant<Base>; B: Variant<Base>; } ");
        duplicate.replace(duplicate.find("Frame: Variant<Base>"), std::string("Frame: Variant<Base>").size(), "Frame: Pair");
        error(duplicate, "one variant per frame");
        auto badCast = variants;
        badCast.replace(badCast.find("!cast(Boiler)"), 13, "!cast(Other)");
        error(badCast, "Invalid variant cast");
        error(V10 + "!structure Base { Type: Boolean; } !structure P { Data: Variant<Base>; } {}",
              "zero-based enum");
        // A bounded packet sizes its addresses from the fixed part and heap capacity.
        const auto bounded = ok(V10 + R"(!structure P { A: ConstantString<4>; B: ResizableString<10>; C: Radix<10>; }
!transport(Binding, "#b"); {"r":{"controls":[{"h":{"controls":[!use P as p;]}}]}})");
        check(bounded.layout["structures"]["P"]["packet"]["address_width"] == 2 &&
                  bounded.layout["structures"]["P"]["packet"]["heap_capacity"] == 20,
              "Bounded address width");
        // Language 9 sources keep their frames.
        check(ok(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f;]}})").layout["structures"]["HudFrame"].contains("frame"),
              "Language 9 keeps frames");

        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as a; {"x":{"controls":[!use HudFrame as b;]}}]}}]}})",
              "a channel carries one packet");
        error(V10 + Frame + R"({"r":{"controls":[!use HudFrame as f at(3);]}})", "A packet has no slot allocation");
        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as f; {"x":{"text":!length(!ref(f.Seq))}}]}}]}})",
              "is a number");
        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as f; {"x":{"text":!max_length(!ref(f.Note))}}]}}]}})",
              "unbounded ResizableString");
        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as f; {"x":{"text":!byte_length(!ref(f.Wrench.Rows))}}]}}]}})",
              "is an array");
        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as f; {"x":{"text":!length(f.Note)}}]}}]}})", "takes a packet field");
        error(V10 + Frame + R"({"r":{"controls":[{"h":{"controls":[!use HudFrame as f; {"x":{"text":!length(!ref(f.Oxygen.present))}}]}}]}})",
              "not .present");
        error(V10 + R"(!structure D { a: Radix<4>; } {"r":{"controls":[!use D as d; {"x":{"text":!length(!ref(d.a))}}]}})",
              "needs a language 10 packet structure");
        error(V10 + R"(!structure D { a: Radix<4>; } {"r":{"controls":[!use D as d; {"x":{"text":!heap_size(d)}}]}})",
              "needs a language 10 packet structure");
        error(V9 + Frame + R"({"r":{"controls":[!use HudFrame as f; {"x":{"text":!heap_size(f)}}]}})", "requires !language 10");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "Transport tests passed\n";
}
