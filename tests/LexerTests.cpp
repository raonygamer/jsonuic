#include "../src/Internal.hpp"
#include <algorithm>
#include <regex>
#include <set>

namespace jsonuic::detail {
std::vector<Token> legacyLex(const std::string& file, const std::string& text) {
    // Anchored token recognition only; nesting is handled by the parser.
    static const std::regex token(
        R"jx((\s+|//[^\r\n]*|/\*[\s\S]*?\*/)|("(?:[^"\\\r\n]|\\.)*")|([!#]?[A-Za-z_][A-Za-z_0-9]*)|((?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)|([{}\[\]():;,<>.+*/=\-]))jx");
    std::vector<Token> result;
    size_t offset = 0;
    while (offset < text.size()) {
        std::match_results<std::string::const_iterator> match;
        if (!std::regex_search(text.begin() + static_cast<ptrdiff_t>(offset), text.end(), match, token,
                               std::regex_constants::match_continuous))
            throw Failure("Unexpected character or unterminated string/comment", {file, offset, offset + 1});
        const auto length = static_cast<size_t>(match.length());
        if (!match[1].matched)
            result.push_back({match.str(), {file, offset, offset + length}});
        offset += length;
    }
    result.push_back({"", {file, offset, offset}});
    return result;
}
} // namespace jsonuic::detail

#include <iostream>
#include <random>
using namespace jsonuic::detail;
int main() {
    try {
        std::vector<std::string> samples = {"!language latest; {\"namespace\":\"test\",\"value\":1.25e-3}",
                                            "// comment\r\n/* block */ #property !directive \"Unicode °C\"",
                                            "0 01 1. 1.e+ 1e-3 10E+02 -2.0 3e",
                                            "/* unfinished",
                                            "\"bad\nstring\"",
                                            "\"escaped \\\"quote\\\" \\u1234\"",
                                            "\"backslash\\\r\"",
                                            "\"backslash\\\n\""};
        std::mt19937 random(17391);
        const std::string alphabet = "abcXYZ_01239!#{}[]():;,<>.+*/=- \\\"\r\n\t";
        for (size_t i = 0; i < 3000; ++i) {
            std::string value;
            for (size_t n = random() % 100; n; --n)
                value += alphabet[random() % alphabet.size()];
            samples.push_back(value);
        }
        for (const auto& text : samples) {
            std::vector<Token> expected, actual;
            std::optional<size_t> oldError, newError;
            try {
                expected = legacyLex("fixture", text);
            } catch (const Failure& error) {
                oldError = error.span.begin;
            }
            try {
                actual = lex("fixture", text);
            } catch (const Failure& error) {
                newError = error.span.begin;
            }
            if (oldError != newError || (!oldError && expected.size() != actual.size()))
                throw std::runtime_error("Lexer differs from frozen baseline");
            for (size_t i = 0; !oldError && i < expected.size(); ++i)
                if (expected[i].text != actual[i].text || expected[i].span.begin != actual[i].span.begin ||
                    expected[i].span.end != actual[i].span.end)
                    throw std::runtime_error("Lexer token/span differs from frozen baseline");
        }
        for (const auto& value : {std::string("raw\tcontrol"), std::string("\xff")})
            if (jsonuic::Compiler{}
                    .compileText("invalid", "!language latest; {\"text\":\"" + value + "\"}")
                    .ok())
                throw std::runtime_error("Fast string decoding must retain JSON validation");
        std::cout << "Lexer matches frozen regex implementation across " << samples.size() << " inputs\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
