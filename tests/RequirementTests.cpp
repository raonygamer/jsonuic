#include "jsonuic/ObjectFile.hpp"
#include <iostream>
#include <map>
#include <stdexcept>
using namespace jsonuic;
namespace {
void check(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}
const std::map<std::string, std::string> library = {
    {"types.jsonui", "!language latest; !export structure A { a: Radix<4>; } !export structure B { b: Radix<4>; }"},
    {"other_types.jsonui", "!language latest; !export structure A { a: Radix<4>; }"},
    {"widgets.jsonui", R"(!language latest; !import { A, B } from "types.jsonui";
{"namespace":"widgets",
 !requires(!ancestor_uses<B>, "widgets need B") !template<Instance<A> F> "panel":{"type":"label","text":!ref(F.a)},
 !template<Instance<A> F> "outer":{"controls":[{"inner@widgets.needs_b":{}}]},
 !requires(!ancestor_uses<B>, "inner needs B") "needs_b":{"type":"label"}})"},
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
const std::string Head = "!language latest;\n!structure A { a: Radix<4>; }\n!structure B { b: Radix<4>; }\n";
Result ok(const std::string& body, const std::string& head = Head) {
    const Compiler compiler(options());
    const auto source = head + body;
    auto direct = compiler.compileText("entry.jsonui", source);
    if (!direct.ok())
        throw std::runtime_error("Unexpected error: " + direct.diagnostics.front().message + "\n" + source);
    auto build = compiler.compileObject("entry.jsonui", source);
    check(build.result.ok(), "Object compile failed");
    std::vector<ObjectFile> objects{build.object};
    if (source.find("widgets.jsonui") != std::string::npos)
        objects.push_back(compiler.compileObject("widgets.jsonui", library.at("widgets.jsonui")).object);
    const auto linked = compiler.linkObjects(objects);
    check(linked.front().ok() && linked.front().document == direct.document, "Object path differs\n" + source);
    auto warm = compiler.compileObject("entry.jsonui", source, &build.object);
    objects.front() = warm.object;
    check(warm.result.ok() && compiler.linkObjects(objects).front().document == direct.document,
          "Warm incremental path differs\n" + source);
    return direct;
}
void error(const std::string& body, const std::string& expected, const std::string& head = Head) {
    const auto result = Compiler(options()).compileText("entry.jsonui", head + body);
    check(!result.ok(), "Expected error '" + expected + "' for\n" + body);
    check(result.diagnostics.front().message.find(expected) != std::string::npos,
          "Expected '" + expected + "', received '" + result.diagnostics.front().message + "'");
    check(result.artifacts.empty(), "Failed compilation exposes artifacts");
}
} // namespace
int main() {
    try {
        // Satisfied by a !use declared by any ancestor's controls.
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{"type":"label"},
 "root":{"controls":[!use A as a; {"l@t.lbl":{}}, {"x":{"controls":[{"y":{"controls":[{"deep@t.lbl":{}}]}}]}}]}})");
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 "root":{"controls":[!packgroup bus [!use A as a; !use B as b]; {"l@t.lbl":{}}]}})");
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 "root":{"controls":[!use in range(2) A as many[]; {"l@lbl":{}}]}})");
        // Requirements emit nothing.
        const auto with = ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) !requires(1 = 1) "lbl":{"type":"label"},
 "root":{"controls":[!use A as a; {"l@t.lbl":{}}]}})");
        const auto without = ok(R"({"namespace":"t", "lbl":{"type":"label"},
 "root":{"controls":[!use A as a; {"l@t.lbl":{}}]}})");
        check(with.document == without.document && with.layout == without.layout, "Requirements change output");
        // Boolean structure: or, and, not, parentheses and arithmetic.
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A> or !ancestor_uses<B>) "either":{},
 !requires(not !ancestor_uses<B>) "never_b":{},
 !requires((!ancestor_uses<A> and 2 * 3 = 6) or false) "math":{},
 "root":{"controls":[!use A as a; {"e@t.either":{}}, {"n@t.never_b":{}}, {"m@t.math":{}}]}})");
        error(R"({"namespace":"t", !requires(not !ancestor_uses<B>, "no B here") "never_b":{},
 "root":{"controls":[!use B as b; {"n@t.never_b":{}}]}})",
              "Requirement of 'never_b' not met by 'n': no B here");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A> and !ancestor_uses<B>) "both":{},
 "root":{"controls":[!use A as a; {"x":{"controls":[{"b@t.both":{}}]}}]}})",
              "!requires(!ancestor_uses<A> and !ancestor_uses<B>)");
        // Missing, sibling, descendant and self declarations do not count.
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>, "needs A") "lbl":{},
 "root":{"controls":[{"l@t.lbl":{}}]}})",
              "not met by 'l': needs A; add a matching !requires to 'root' to defer it");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 "root":{"controls":[{"s":{"controls":[!use A as a;]}}, {"l@t.lbl":{}}]}})",
              "not met by 'l'");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 "root":{"controls":[{"l@t.lbl":{"controls":[!use A as a;]}}]}})",
              "not met by 'l'");
        // Deferral: own and-only requirements, templates and derived definitions.
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 !requires(!ancestor_uses<A> and !ancestor_uses<B>) "box":{"controls":[{"l@t.lbl":{}}]},
 "root":{"controls":[!use A as a; !use B as b; {"b@t.box":{}}]}})");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 !requires(!ancestor_uses<A> or !ancestor_uses<B>) "box":{"controls":[{"l@t.lbl":{}}]},
 "root":{"controls":[!use B as b; {"b@t.box":{}}]}})",
              "not met by 'l'");
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 !template<Integer N> "row":{"layer":N,"controls":[{"l@t.lbl":{}}]},
 "root":{"controls":[!use A as a; {"r@t.row<1>":{}}]}})");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>, "row content needs A") "lbl":{},
 !template<Integer N> "row":{"layer":N,"controls":[{"l@t.lbl":{}}]},
 "root":{"controls":[{"r@t.row<1>":{}}]}})",
              "Requirement of 'row' not met by 'r': row content needs A");
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{"type":"label"}, "derived@t.lbl":{"alpha":0.5},
 "twice@t.derived":{}, "root":{"controls":[!use A as a; {"d@t.twice":{}}]}})");
        error(R"({"namespace":"t", !requires(!ancestor_uses<A>, "base needs A") "lbl":{}, "derived@t.lbl":{},
 "root":{"controls":[{"d@t.derived":{}}]}})",
              "Requirement of 'derived' not met by 'd': base needs A");
        // Instance parameters prove their structure inside the template.
        ok(R"({"namespace":"t", !requires(!ancestor_uses<A>) "lbl":{},
 !template<Instance<A> F> "panel":{"text":!ref(F.a),"controls":[{"l@t.lbl":{}}]},
 "root":{"controls":[!use A as a; {"p@t.panel<a>":{}}]}})");
        // Template requirements: above, between, several, with parameters.
        ok(R"({"namespace":"t", !requires(N > 0) !template<Integer N> !requires(N < 10, "small") "lbl":{"layer":N},
 "root":{"controls":[{"a@t.lbl<1>":{}}, {"b@t.lbl<9>":{}}]}})");
        error(R"({"namespace":"t", !requires(N > 0) !template<Integer N> !requires(N < 10, "small") "lbl":{"layer":N},
 "root":{"controls":[{"a@t.lbl<10>":{}}]}})",
              "Requirement of 'lbl' not met by 'a': small");
        error(R"({"namespace":"t", !requires(N > 0) !template<Integer N> "lbl":{"layer":N},
 "root":{"controls":[{"a@t.lbl<0>":{}}]}})",
              "!requires(N > 0)");
        error(R"({"namespace":"t", !requires(!ancestor_uses<T>) !template<Type T> "lbl":{},
 "root":{"controls":[!use A as a; {"x@t.lbl<B>":{}}]}})",
              "not met by 'x'");
        ok(R"({"namespace":"t", !requires(!ancestor_uses<T>) !template<Type T> "lbl":{},
 "root":{"controls":[!use A as a; {"x@t.lbl<A>":{}}]}})");
        // Imported templates carry their own and inherited requirements.
        ok(R"(!import { A, B } from "types.jsonui"; !import { panel, outer } from "widgets.jsonui";
{"namespace":"h","root":{"controls":[!use A as a; !use B as b; {"p@widgets.panel<a>":{}}, {"o@outer<a>":{}}]}})",
           "!language latest;\n");
        error(R"(!import { A, B } from "types.jsonui"; !import { panel } from "widgets.jsonui";
{"namespace":"h","root":{"controls":[!use A as a; {"p@widgets.panel<a>":{}}]}})",
              "Requirement of 'widgets.panel' not met by 'p': widgets need B", "!language latest;\n");
        error(R"(!import { A, B } from "types.jsonui"; !import { outer } from "widgets.jsonui";
{"namespace":"h","root":{"controls":[!use A as a; {"o@widgets.outer<a>":{}}]}})",
              "inner needs B", "!language latest;\n");
        error(R"(!import { A } from "other_types.jsonui"; !import { B } from "types.jsonui";
!import { panel } from "widgets.jsonui";
{"namespace":"h","root":{"controls":[!use B as b; !use A as a; {"p@widgets.panel<a>":{}}]}})",
              "requires Instance<A>", "!language latest;\n");
        // Placement.
        error(R"({"namespace":"t", "root":{"controls":[{"x":{"controls":[{ !requires(1 = 1) "y":{}}]}}]}})",
              "!requires belongs above a root control definition");
        error(R"({"namespace":"t", "root":{ !requires(1 = 1) "type":"panel"}})",
              "!requires belongs above a root control definition");
        error(R"({ !requires(1 = 1) "namespace":"t"})", "!requires must precede a control definition");
        error(R"({"namespace":"t", "x":{}, !requires(1 = 1) })", "!requires must precede a control definition");
        error(R"({"namespace":"t", !requires(1 = 1) "value": 3})", "!requires must precede a control definition");
        error(R"({"namespace":"t", !requires(1 = 1 "x":{}})", "Unterminated !requires");
        error(R"({"namespace":"t", "x":{"visible":!expr(!ancestor_uses<A>)}})", "only valid in !requires");
        error(R"({"namespace":"t", !requires(!ancestor_uses<Missing>) "x":{}})", "requires a structure type");
        error(R"({"namespace":"t", !requires(1.5 > 1) "x":{}, "root":{"controls":[{"y@t.x":{}}]}})",
              "Compile-time conditions take integers");
        error(R"({"namespace":"t", !requires(!ref(this.property.x) = 1) "x":{}, "root":{"controls":[{"y@t.x":{}}]}})",
              "Unsupported predicate");

        // Compiler assertions: header, document root and trailer, after allocation.
        ok(R"(!compiler_assert(!sizeof<A> = 1, "A fits one slot");
!compiler_assert(true);
{"namespace":"t", !compiler_assert(!offsetof<second> = 1), "root":{"controls":[!use A as first; !use B as second;]}}
!compiler_assert(!offsetof<first> + !sizeof<B> < 3, "packed"); !emitlayout(root) to "layout.json";)");
        error(R"(!compiler_assert(!sizeof<A> = 2, "A must take two slots"); {})", "Compiler assertion failed: A must take two slots");
        error(R"({} !compiler_assert(1 > 2);)", "Compiler assertion failed: 1 > 2");
        error(R"({"namespace":"t","root":{"controls":[!use A as x;]}, !compiler_assert(!offsetof<x> = 3, "x at 3")})",
              "Compiler assertion failed: x at 3");
        error(R"({"namespace":"t","r1":{"controls":[!use A as x;]},"r2":{"controls":[!use A as x;]}}
!compiler_assert(!offsetof<x> = 0);)",
              "!offsetof is ambiguous");
        error(R"({} !compiler_assert(!offsetof<nowhere> = 0);)", "must be allocated before !offsetof");
        error(R"({} !compiler_assert("text" = 1);)", "Compile-time conditions take integers");
        error(R"({} !compiler_assert(1 / 0 = 1);)", "Division by zero");
        error(R"({"root":{"controls":[{"x":{"controls":[ !compiler_assert(true) ]}}]}})", "");
        error(R"({"namespace":"t","root":{ !compiler_assert(true), "type":"panel"}})",
              "!compiler_assert belongs at the document root or among declarations");

        // Version gates.
        const std::string v8 = "!language 8;\n!structure A { a: Radix<4>; }\n";
        error(R"({"namespace":"t", !requires(1 = 1) "x":{}})", "requires !language 9", v8);
        error(R"(!compiler_assert(true); {})", "requires !language 9", v8);
        error(R"({"namespace":"t", !template<Instance<A> F> "x":{}})", "requires !language 9", v8);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    std::cout << "Requirement tests passed\n";
}
