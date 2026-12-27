#include "jsonuic/Compiler.hpp"
#include "jsonuic/LanguageDocumentation.hpp"
#include <iostream>
#include <stdexcept>
using namespace jsonuic;
namespace {
void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string source(int version, const std::string& body) {
    return "!language " + std::to_string(version) + ";\n" + body;
}
void error(const Result& result, const std::string& expected) {
    check(!result.ok() && result.diagnostics.size() == 1, "Expected one error: " + expected);
    check(result.diagnostics[0].message.find(expected) != std::string::npos, result.diagnostics[0].message);
    check(result.artifacts.empty(), "Failed compilation must not expose artifacts");
}
}
int main() {
    try {
        Compiler compiler;
        const auto latest = compiler.compileText("latest", "!language latest; !structure I { n: Radix<2>; } !structure O { i: I; } {}");
        check(latest.ok() && latest.languageVersion == LanguageVersion && latest.metadata()["language_version"] == LanguageVersion,
              "latest explicitly resolves to the compiler's maximum supported version");
        for (int version = 1; version <= LanguageVersion; ++version) {
            auto result = compiler.compileText("base", source(version, R"(
!const COUNT = 2; !const HIGH = 16;
!structure Data { value: Radix<HIGH>; item: ItemSlot; }
{"namespace":"base", !template<Integer I> "label":{"text":!ref(records[I].value)},
"main":{"controls":[!packgroup data [!use in range(COUNT) Data as records[]]; {"v@label<1>":{}}]}}
)"));
            check(result.ok(), "Base language works at version " + std::to_string(version));
            check(result.languageVersion == version && result.metadata()["language_version"] == version,
                  "Metadata reports the declaration, not the compiler maximum");
            check(result.document.dump().find("!language") == std::string::npos, "Header removed from native output");
        }
        for (const auto& body : {"", "{}", "!structure Data { x: ItemSlot; }", "// comment\n{}"})
            error(compiler.compileText("missing", body), "Missing language version");
        error(compiler.compileText("future", source(LanguageVersion + 1, "{}")), "Unsupported language version");
        for (const auto& header : {"!language 0;", "!language 999999999999999999999999999999;"})
            error(compiler.compileText("invalid", std::string(header) + "{}"), "Unsupported language version");
        for (const auto& header : {"!language -1;", "!language 1.0;", "!language 1e0;", "!language VERSION;", "!language \"5\";", "!language \"latest\";", "!language Latest;"})
            error(compiler.compileText("invalid", std::string(header) + "{}"), "integer version literal");
        error(compiler.compileText("semicolon", "!language 5 {}"), "Expected ';'");
        error(compiler.compileText("late", "!const N=1; !language 5; {}"), "Missing language version");
        for (const auto& body : {"!language 5; {}", "{} !language 5;", "{\"x\":!language 5;}"})
            error(compiler.compileText("duplicate", source(5, body)), "exactly once");
        check(compiler.compileText("comments", "/* !language 99; */\n!language 1; {\"text\":\"!language 8; !expandrange(x,0,3)\"}").ok(),
              "Comments and string contents do not count as syntax");

        struct Feature { int minimum; const char* body; };
        const Feature features[] = {
            {8, R"({"namespace":"t",!template<String S> "unused":{}})"},
            {8, R"({"namespace":"t",!template<Control C> "unused":{}})"},
            {8, R"({"namespace":"t",!template<Type T, Boolean B, Radix<4> N> "unused":{}})"},
            {2, "!const N = 2 * 3; {}"},
            {2, "!const N = !expr(2); {}"},
            {2, "!compiler optimize disable; {}"},
            {2, R"({"root":{"property_bag":{"#x":1},"alpha":!ref(this.property.x)}})"},
            {2, R"(!structure D { item: ItemSlot; } {"root":{"controls":[!use D as d !alias("stable")]}})"},
            {3, R"(!structure D { n: Radix<16>; } {"root":{"controls":[!use in range(3) D as d[]; {"v":{"text":!ref(d[1+1].n)}}]}})"},
            {3, R"(!structure D { n: Radix<16>; } {"root":{"controls":[!use in range(3) D as d[]; {"v":{"property_bag":{"#pick":1},"text":!ref(d[this.property.pick].n)}}]}})"},
            {3, R"(!structure D { n: Radix<16>; } {"root":{"controls":[!use in range(3) D as d[]; {"v":{"property_bag":{"#pick":1},"text":!ref(d[!expandrange(this.property.pick,0,3)].n)}}]}})"},
            {4, R"({"root":{"property_bag":{"#x":1},"controls":[{"v":{"text":!ref(ancestor.property.x)}}]}})"},
            {4, R"({"root":{"controls":[{"peer":{"property_bag":{"#x":1}}},{"v":{"text":!ref(sibling("peer").property.x)}}]}})"},
            {5, "!structure Inner { n: Radix<16>; } !structure Outer { inner: Inner; } {}"},
            {5, "!const N = 8; !structure D { n: Radix<(N * 2 - 1) + 1>; } {}"},
            {5, "!structure D { n: Radix<((15)) + 1>; } {}"},
            {5, "!structure D { n: Radix<!expr(16)>; } {}"},
            {6, "!enum State : Radix<3> { Idle; Running; Done; } !structure D { state: State; } {}"},
            {7, "!structure D { a: Radix<2>; b: Radix<2> !transform(X -> !expr(X * this.a)); } {}"}
        };
        for (const auto& feature : features) {
            for (int version = 1; version <= LanguageVersion; ++version) {
                const auto result = compiler.compileText("feature", source(version, feature.body));
                if (version < feature.minimum) {
                    error(result, "requires !language");
                    check(result.diagnostics[0].source.file == "feature" && result.diagnostics[0].source.begin > 12,
                          "Feature error points at feature, not header");
                } else check(result.ok(), result.diagnostics.empty() ? "Feature supported" : result.diagnostics[0].message);
            }
        }
        for (const auto& body : {"!const N = !rand(0, 1); {}", "!const N = !cos(0); {}",
                                 "!const N = !sin(0); {}", "!const N = 3 % 2; {}",
                                 R"({!for i in range(2) {"key_${i}":i}})"})
            error(compiler.compileText("older", source(10, body)), "requires !language 11");
        for (const auto& [body, message] : std::vector<std::pair<std::string, std::string>>{
                 {"!const X = !rand(4, 1); {}", "minimum exceeds maximum"},
                 {"!const X = !rand(0, 1, -1); {}", "precision"},
                 {"!const SEED = 0.5; !const X = !rand(0, 9); {}", "integer"},
                 {R"(!const X = !sin("angle"); {})", "number"},
                 {"!const X = !cos(1, 2); {}", "Expected ')'"},
                 {"!const X = 1.0 / 0; {}", "Division by zero"},
                 {"!const X = 9223372036854775807 + 1; {}", "overflow"},
                 {"!const X = 2 % 0; {}", "Remainder by zero"},
                 {R"({!for i in range(2) {"same":i}})", "Duplicate object key"},
                 {R"({!for i in range(1) {!const i = 2; "a":i}})", "Duplicate loop constant"},
                 {R"({!for i in range(1) {!const v = 2; "a":v}, "b":v})", "Expected JSON value"}})
            error(compiler.compileText("invalid", source(11, body)), message);
        for (const auto& name : {"!language", "latest"}) {
            const auto& doc = languageDocumentation().at(name);
            check(doc.find("currently " + std::to_string(LanguageVersion) + ")") != std::string::npos,
                  "Editor documentation must track the supported language version");
        }
        for (const auto& name : {"!rand", "!sin", "!cos", "!round", "!for", "range", "!const"})
            check(languageDocumentation().contains(name), "Missing editor help for " + std::string(name));
        for (const auto& body : {"!const Variant = 1;", "!using ResizableArray = Radix;",
                                 "!enum Instance : Radix<2> { A; }", "!const A = [1]; !using A = Radix;"})
            error(compiler.compileText("names", source(11, body)), "reserved");
        for (const auto& body : {R"({!template<> "u":{"x":0, !for i in range(1) {"k":i}}})",
                                 R"({!template<> "u":{"x":[!for i in range(1) {!const N=i; "k":N}]}})"})
            error(compiler.compileText("unused", source(10, body)), "requires !language 11");
        for (const auto& body : {R"({!for i in range(0,20001,2) {"k_${i}":i}})",
                                 R"({"x":[!for i in range(0,20001,2) i]})",
                                 R"(!structure D { n: Radix<2>; } {"x":[!use in range(0,20001,2) D as a[]]})"})
            error(compiler.compileText("limit", source(11, body)), "at most 10000 iterations");
        const auto ranges = compiler.compileText("ranges", source(11, R"(
!const N = 5;
!enum E : Radix<1 + N % 3> { a = N % 2; }
!structure D { n: Radix<N % 3>; }
{"root":{"controls":[!use in range(1, N + 1, 2) D as a[]]},
 !for i in range(1, N + 1, 2) {"k_${i}":i},
 "xs":[!for i in range(1, N + 1, 2) i], "e":E.a}
)"));
        check(ranges.ok() && ranges.document["xs"] == Json::array({1,3,5}) &&
                  ranges.document["k_5"] == 5 && ranges.document["e"] == 1,
              "Static integer expressions must agree across range, enum and type bounds");
        // An unused generic body must still respect the authored language contract.
        for (const auto& reference : {"!ref(this.property.x)", "!ref(d[1+1].n)", "!ref(ancestor.property.x)", "!ref(d.inner.n)", "!ref(d.inner.present.n)"})
            error(compiler.compileText("unused", source(1, std::string("{!template<Integer I> \"unused\":{\"text\":") + reference + "}}")), "requires !language");
        check(compiler.compileText("presence", source(1, R"(
!structure D { n: Radix<16>; }
{"root":{"controls":[!use D as d; {"v":{"visible":!ref(d.n.present)}}]}}
)")).ok(), "Leaf .present is a version-1 feature, not a nested field reference");
        error(compiler.compileText("empty-loop", source(1,
            R"({"root":{"controls":[!for i in range(0) {"v":{"text":!ref(this.property.x)}}]}})")), "requires !language 2");

        const auto rangedBody = std::string(features[10].body);
        auto canonical = compiler.compileText("hint", source(3, rangedBody));
        check(canonical.ok() && canonical.hints.size() == 1 && canonical.diagnostics.empty(), "Hints never fail compilation");
        const auto hint = canonical.hints.front();
        check(source(3, rangedBody).substr(hint.source.begin, hint.source.end - hint.source.begin) == "!expandrange",
              "Hint spans just the directive");
        auto legacyBody = rangedBody;
        legacyBody.replace(legacyBody.find("!expandrange"), 12, "!compiledrange");
        auto legacy = compiler.compileText("legacy", source(3, legacyBody));
        error(legacy, "Expected literal, !ref or parenthesized expression");
        check(legacy.hints.empty(), "Removed directive must not produce expansion or rename hints");
        check(source(3, legacyBody).substr(legacy.diagnostics[0].source.begin,
              legacy.diagnostics[0].source.end - legacy.diagnostics[0].source.begin) == "!compiledrange",
              "Removed directive error points at the unsupported token");
        check(!languageDocumentation().contains("!compiledrange") && languageDocumentation().contains("!expandrange"),
              "Only the renamed directive has language documentation");
        auto templates = compiler.compileText("hints", source(3, R"(
!structure D { n: Radix<16>; }
{!template<Integer I> "v":{"property_bag":{"#pick":I},"text":!ref(d[!expandrange(this.property.pick,0,3)].n)},
"root":{"controls":[!packgroup data [!use in range(3) D as d[]]; !for i in range(3) {"v_<i>@v<i>":{}}]}}
)"));
        check(templates.ok() && templates.hints.size() == 1, "One hint per authored directive, not per expansion");

        std::string importedText;
        Options options;
        options.resolveImport = [&](const std::string&, const std::string&) { return Source{"library", importedText}; };
        Compiler imports(options);
        importedText = "!language latest; !export const N = 1;";
        check(imports.compileText("entry", "!language latest; !import { N } from \"library\"; {}").ok(), "latest works in imports");
        error(imports.compileText("entry", source(LanguageVersion - 1, "!import { N } from \"library\"; {}")),
              "requires !language " + std::to_string(LanguageVersion));
        for (int caller = 1; caller <= LanguageVersion; ++caller) {
            for (int dependency = 1; dependency <= LanguageVersion; ++dependency) {
                importedText = source(dependency, "!export const N = 1;");
                const auto result = imports.compileText("entry", source(caller, "!import { N } from \"library\"; {}"));
                if (dependency > caller) {
                    error(result, "Importing 'library' requires !language " + std::to_string(dependency));
                    check(result.diagnostics[0].source.file == "entry", "Version mismatch located at import");
                } else check(result.ok() && result.languageVersion == caller, "Imports validate their own versions");
            }
        }
        importedText = R"(!language 11; !export const SEED = 8; !export const steps = [0.3, 0.7];)";
        const auto aliased = imports.compileText("entry", source(11, R"(
!import { SEED, steps } from "library";
!using delays = steps;
!const low = delays[0];
!using minimum = low;
{"x":!rand(minimum, delays[1])}
)"));
        const auto direct = compiler.compileText("direct", source(11, R"(!const SEED = 8; {"x":!rand(0.3, 0.7)})"));
        check(aliased.ok() && direct.ok() && aliased.document == direct.document,
              "Imports and aliases preserve the seed, array and float values");
        importedText = "!export const N = 1;";
        auto missing = imports.compileText("entry", source(5, "!import { N } from \"library\"; {}"));
        error(missing, "Missing language version");
        check(missing.diagnostics[0].source.file == "library", "Missing header points at dependency");
        importedText = source(1, "!export const N = 1 + 2;");
        error(imports.compileText("entry", source(5, "!import { N } from \"library\"; {}")), "requires !language 2");
        std::cout << "Language version and range hint tests passed\n";
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
