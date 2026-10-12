#include "../src/NativeExpression.hpp"
#include <iostream>
#include <stdexcept>
using namespace bedrock::jsonui::detail;
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
int main() {
    try {
        const NativeExpressionTypes types{{"#i", NativeType::Integer},
                                          {"#j", NativeType::Integer},
                                          {"$f", NativeType::Float},
                                          {"#b", NativeType::Boolean},
                                          {"#s", NativeType::String}};
        const auto simplify = [&](const std::string& text) { return simplifyNativeExpression(text, types); };
        require(simplify("(((#i) + 0) + 0)") == "(#i)",
                "Integer neutral terms and redundant groups collapse");
        require(simplify("((#i + #j) * 3)") == "((#i + #j) * 3)", "Precedence is preserved");
        require(simplify("(#i / (#j / 2))") == "(#i / (#j / 2) + 0)", "Right division is never reassociated");
        require(simplify("((#i / #j) / 2)") == "(#i / #j / 2)", "Left grouping follows precedence");
        require(simplify("(#b + 0)") == "(#b + 0)", "Boolean-to-integer cast survives");
        require(simplify("((#b / 0) + 0)") == "(#b / 0 + 0)", "Zero division preserves boolean before cast");
        require(simplify("((#b / #i) + 0)") == "(#b / #i + 0)",
                "A possibly zero divisor prevents type inference");
        require(simplify("((#b + 0) + 0)") == "(#b + 0)", "Only the redundant outer cast disappears");
        require(simplify("($f + 0)") == "($f + 0)", "Float signed-zero behavior survives");
        require(simplify("($f * 1)") == "($f * 1)", "Float operations are not treated as integer casts");
        require(simplify("(#s + 0)") == "(#s + 0)", "Overloaded string addition survives");
        require(simplify("((#unknown + 0) + 0)") == "(#unknown + 0 + 0)", "Unknown types are not guessed");
        require(simplify("((#i = #j) = true)") == "(#i = #j)", "Redundant boolean comparison disappears");
        require(simplify("((#i + 0) = true)") == "(#i = true)", "Integer truth conversion is preserved");
        require(simplify("(#i + (#j + 3))") == "(#i + (#j + 3) + 0)", "No arithmetic reassociation");
        require(simplify("('x )) #i + 0' + #s)") == "('x )) #i + 0' + #s)", "Quoted data is preserved");
        require(simplify("(#i != #j)") == "(#i != #j)", "Unsupported grammar falls back unchanged");
        require(nativeExpressionType("(#i / 2)", types) == NativeType::Integer &&
                    nativeExpressionType("(#i * $f)", types) == NativeType::Float &&
                    nativeExpressionType("(#b + 0)", types) == NativeType::Integer &&
                    nativeExpressionType("(#unknown + 0)", types) == NativeType::Unknown,
                "Result types follow proven operands");
        for (const auto* expression : {"(((#i) + 0) + 0)", "(#i / (#j / 2))", "((#b + 0) + 0)",
                                       "(#i * (not (#j = 0)))", "((#i * (not (#j = 0))) * $f / 64)"})
            require(simplify(simplify(expression)) == simplify(expression),
                    "Emission and analysis are idempotent");
        std::cout << "Typed native expression analysis, precedence, casts and delimiter emission passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
