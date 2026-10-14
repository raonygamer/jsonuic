#include "jsonuic/ObjectFile.hpp"
#include <iostream>
#include <random>
#include <stdexcept>
using namespace jsonuic;
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void equal(const Result& a, const Result& b) {
    if (!a.ok())
        for (const auto& diagnostic : a.diagnostics)
            std::cerr << diagnostic.message << '\n';
    require(a.ok() && b.ok(), "Unexpected compilation/link error");
    require(a.document.dump() == b.document.dump(), "Compiled native values or ordering changed");
    require(a.layout == b.layout, "Protocol layout changed");
    require(a.metadata() == b.metadata(), "Source maps, symbols, references or diagnostics changed");
}
int main() {
    try {
        Compiler compiler;
        std::mt19937 rng(127);
        std::string header = "!language latest; !structure Data {Value:Radix<16>;} ";
        std::string body =
            R"({"namespace":"test","first":{"type":"label","text":"First"},"screen":{"controls":[!use Data as data;],"alpha":!expr(!ref(data.Value)*1.0/16)},"last":{"type":"label","text":"Last","user_span":{"file":"test.jsonui","begin":80,"end":90}}})";
        auto initial = compiler.compileObject("test.jsonui", header + body);
        require(initial.result.ok(), "Compile object failed");
        auto previous = std::move(initial.object);
        for (unsigned iteration = 0; iteration < 100; ++iteration) {
            std::string changed = body;
            if (iteration % 3 == 0)
                changed.insert(changed.find("\"screen\""), rng() % 40, ' ');
            if (iteration % 3 == 1)
                changed.replace(changed.find("First"), 5, std::to_string(rng()));
            if (iteration % 3 == 2)
                changed.insert(changed.rfind('}'), ",\"added\":{\"type\":\"label\",\"text\":\"New\"}");
            const auto source = header + changed;
            auto build = compiler.compileObject("test.jsonui", source, &previous);
            require(build.result.ok(), "Incremental compile failed");
            require(build.object.data["incremental"]["reused"].get<size_t>() >= 1,
                    "No unchanged piece reused");
            equal(compiler.linkObject(build.object), compiler.compileText("test.jsonui", source));
            const auto bytes = build.object.encode();
            auto decoded =
                ObjectFile::decode({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, false);
            equal(compiler.linkObject(decoded), build.result);
            previous = std::move(build.object);
        }
        // Literal changes can preserve all optimizer dependencies, including through
        // encoded-cache updates, metadata relocation and a later structural edit.
        std::string literalSource =
            R"(!language latest; {"namespace":"literals","label":{"type":"label","text":"Hello","size":[24,18],"color":[1.0,0.5,0.25],"user_span":{"file":"literal.jsonui","begin":60,"end":70}}})";
        auto literalBuild = compiler.compileObject("literal.jsonui", literalSource);
        auto literalBytes = literalBuild.object.encode();
        for (unsigned i = 0; i < 30; ++i) {
            auto compactObject = ObjectFile::decode(
                {reinterpret_cast<const char*>(literalBytes.data()), literalBytes.size()}, false, false);
            auto changed = literalSource;
            const auto start = changed.find("\"Hello\"");
            changed.replace(start, 7, Json(std::string(i + 1, 'x')).dump());
            changed.insert(changed.find("\"size\""), i + 1, ' ');
            require(compactObject.tryUpdateLiterals("literal.jsonui", changed),
                    "Independent literal edit reran optimization");
            auto updatedBytes = compactObject.encode();
            literalBytes = updatedBytes; // Repeated edits retain the original encoded cache and metadata.
            auto updatedObject =
                ObjectFile::decode({reinterpret_cast<const char*>(updatedBytes.data()), updatedBytes.size()});
            equal(compiler.linkObject(updatedObject), compiler.compileText("literal.jsonui", changed));
            auto structural = changed;
            structural.insert(structural.rfind('}'), ",\"added\":{\"type\":\"panel\"}");
            auto fallback = compiler.compileObject("literal.jsonui", structural, &updatedObject);
            equal(compiler.linkObject(fallback.object), compiler.compileText("literal.jsonui", structural));
        }
        auto dependencyEdit = literalBuild.object;
        auto dependent = literalSource;
        dependent.replace(dependent.find("Hello"), 5, "#new_property");
        require(!dependencyEdit.tryUpdateLiterals("literal.jsonui", dependent),
                "Native-property dependency edit reused stale optimization");
        require(dependencyEdit.data == literalBuild.object.data, "Rejected edit mutated the previous object");
        auto checkGuard = [&](const std::string& source, const std::string& replacement, bool accepted) {
            auto guardBuild = compiler.compileObject("guard.jsonui", source);
            require(guardBuild.result.ok(), "Guard fixture failed to compile");
            auto object = std::move(guardBuild.object);
            auto changed = source;
            changed.replace(changed.find("Hello"), 5, replacement);
            const auto original = object.data;
            const auto actual = object.tryUpdateLiterals("guard.jsonui", changed);
            if (actual != accepted)
                std::cerr << "guard " << replacement.substr(0, 20) << " expected " << accepted << " source "
                          << source << "\n";
            require(actual == accepted, "Unexpected optimization dependency guard result");
            if (accepted)
                equal(compiler.linkObject(object), compiler.compileText("guard.jsonui", changed));
            else
                require(object.data == original, "Rejected guard update mutated the object");
        };
        const std::string smallTree =
            R"(!language latest; {"namespace":"guard","root":{"controls":[{"item":{"type":"label","text":"Hello"}}]}})";
        checkGuard(smallTree, std::string(350, 'x'), false);
        checkGuard(literalSource, "$variable", false);
        checkGuard(literalSource, "label", false);
        Json large = {
            {"namespace", "guard"},
            {"first", {{"type", "label"}, {"text", "Hello"}, {"padding_data", std::string(350, 'p')}}}};
        Json nested = {{"namespace", "guard"},
                       {"root", {{"controls", Json::array({Json{{"first", large["first"]}}})}}}};
        checkGuard("!language latest; " + nested.dump(), "Goodbye", true);
        nested["root"]["controls"].push_back(Json{{"second", large["first"]}});
        checkGuard("!language latest; " + nested.dump(), "Goodbye", false);
        const std::string templated =
            R"(!language latest; {"namespace":"template_test","plain":{"type":"label","text":"Original"}, !template<Integer N> "cell":{"type":"label","text":N},"screen":{"controls":[{"item@cell<3>":{}}]},"last":{"type":"label","text":"Tail"}})";
        auto templateObject = compiler.compileObject("templates.jsonui", templated);
        auto movedTemplate = templated;
        movedTemplate.insert(movedTemplate.find("!template"), 10, ' ');
        auto templateEdit = compiler.compileObject("templates.jsonui", movedTemplate, &templateObject.object);
        require(templateEdit.object.data["incremental"]["reused"].get<size_t>() == 2,
                "Moving a template invalidated independent controls");
        equal(compiler.linkObject(templateEdit.object),
              compiler.compileText("templates.jsonui", movedTemplate));
        std::string imported = "!language latest; !export const SIZE = 3; {}";
        Options options;
        options.resolveImport = [&](const std::string&, const std::string&) {
            return Source{"dep.jsonui", imported};
        };
        Compiler withImport(options);
        const std::string source = "!language latest; !import {SIZE} from \"dep.jsonui\"; "
                                   "{\"namespace\":\"imported\",\"label\":{\"size\":[SIZE,20]}}";
        auto cached = withImport.compileObject("main.jsonui", source);
        imported = "!language latest; !export const SIZE = 9; {}";
        auto updated = withImport.compileObject("main.jsonui", source, &cached.object);
        equal(withImport.linkObject(updated.object), withImport.compileText("main.jsonui", source));
        require(updated.object.data["incremental"]["reused"] == 0,
                "Changed import did not invalidate parsed definitions");
        auto corrupt = updated.object.encode();
        corrupt[25] ^= 1;
        bool rejected = false;
        try {
            ObjectFile::decode({reinterpret_cast<const char*>(corrupt.data()), corrupt.size()});
        } catch (const std::exception&) {
            rejected = true;
        }
        require(rejected, "Corrupt object accepted");
        // A missing inherited symbol is a link error, not a compile-time dependency.
        auto external = compiler.compileObject(
            "external.jsonui", "!language latest; {\"namespace\":\"external\",\"button@common.button\":{}}");
        require(external.result.ok(), "External native symbol rejected at compile time");
        require(!compiler.linkObject(external.object).ok(), "Unresolved external symbol accepted");
        const auto catalog =
            interfaceCatalog(Json::parse(R"({"namespace":"common","button":{"type":"button"}})"));
        require(compiler.linkObject(external.object, {catalog}).ok(), "Native declaration failed to resolve");
        std::cout << "100 incremental edits preserve exact output, native types and metadata\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
