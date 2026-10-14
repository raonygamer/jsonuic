#include "../src/NativeExpression.hpp"
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace jsonuic::detail;
using jsonuic::Json;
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
        require(simplify("(#i * (#j = 2) > 0 and #j = 2)") == "(#i > 0 and #j = 2)",
                "A repeated boolean guard proves an integer mask equals one");
        require(simplify("($f * (#j = 2) > 0 and #j = 2)").find(" * ") != std::string::npos,
                "Mask elimination does not rewrite float multiplication");
        std::vector<std::vector<Json>> leaves;
        auto shared =
            parameterizeNativeExpressions({"(#a * 2 + #a)", "(#b * 3 + #b)"}, [&](const auto& values) {
                leaves.push_back(values);
                return "$p" + std::to_string(leaves.size());
            });
        require(shared && leaves.size() == 3 && leaves[0][0] == "#a" && leaves[1][1] == 3,
                "Expression anti-unification distinguishes property leaves and integer leaves");
        require(!parameterizeNativeExpressions({"(#a * 2)", "(#b + 3)"},
                                               [&](const auto&) {
                                                   throw std::runtime_error(
                                                       "Must validate operator shape before creating holes");
                                                   return "";
                                               }),
                "Different operators cannot be substituted as parameters");
        require(!parameterizeNativeExpressions({"('#a' + 2)", "('#b' + 3)"},
                                               [&](const auto&) {
                                                   throw std::runtime_error(
                                                       "Quoted data must not become property holes");
                                                   return "";
                                               }),
                "Quoted tokens retain literal semantics");
        std::vector<std::string> expressions(
            12, "(#payload / 13 - #payload / 13 / 17 * 17 + (#payload < 0) * 7)");
        const auto original = expressions;
        size_t next = 0;
        const auto helpers = extractNativeCommonExpressions(
            expressions, [&] { return "#helper" + std::to_string(next++); }, 4);
        require(!helpers.empty() && helpers.size() <= 4, "Decoder CSE has a bounded helper budget");
        std::map<std::string, std::string> expanded;
        for (const auto& [name, expression] : helpers)
            expanded[name] = rewriteNativeTokens(expression, [&](const auto& token) {
                return expanded.contains(token) ? expanded.at(token) : token;
            });
        for (size_t i = 0; i < expressions.size(); ++i) {
            const auto restored = rewriteNativeTokens(expressions[i], [&](const auto& token) {
                return expanded.contains(token) ? expanded.at(token) : token;
            });
            require(simplifyNativeExpression(restored, {{"#payload", NativeType::Integer}}) ==
                        simplifyNativeExpression(original[i], {{"#payload", NativeType::Integer}}),
                    "Expanding CSE helpers recovers the original arithmetic tree");
        }
        std::vector<std::string> tied;
        for (const auto* token : {"#zzzzzzz", "#aaaaaaa"})
            for (size_t i = 0; i < 12; ++i)
                tied.push_back(rewriteNativeTokens(original.front(), [&](const auto& name) {
                    return name == "#payload" ? std::string(token) : name;
                }));
        const auto tiedHelpers = extractNativeCommonExpressions(tied, [] { return "#tie"; }, 1);
        require(tiedHelpers.size() == 1 && tiedHelpers.front().second.find("#aaaaaaa") != std::string::npos &&
                    tiedHelpers.front().second.find("#zzzzzzz") == std::string::npos,
                "Equal-benefit candidates retain lexical tie breaking independent of hash order");
        std::vector<std::string> overlapping;
        for (size_t i = 0; i < 48; ++i) {
            const auto common =
                i % 2 ? "#payload / 13 - #payload / 13 / 17 * 17" : "#payload / 19 - #payload / 19 / 23 * 23";
            overlapping.push_back("((" + std::string(common) + ") * " + std::to_string(i % 3 + 2) + " + (" +
                                  common + ") / " + std::to_string(i % 5 + 2) + ")");
        }
        const auto overlappingOriginal = overlapping;
        size_t overlapId = 0;
        const auto overlappingHelpers = extractNativeCommonExpressions(
            overlapping, [&] { return "#overlap" + std::to_string(overlapId++); }, 16, 5);
        require(overlappingHelpers.size() > 1,
                "Overlapping candidates exercise successive incremental updates");
        std::map<std::string, std::string> overlappingExpanded;
        for (const auto& [name, expression] : overlappingHelpers)
            overlappingExpanded[name] = rewriteNativeTokens(expression, [&](const auto& token) {
                return overlappingExpanded.contains(token) ? overlappingExpanded.at(token) : token;
            });
        for (size_t i = 0; i < overlapping.size(); ++i) {
            const auto restored = rewriteNativeTokens(overlapping[i], [&](const auto& token) {
                return overlappingExpanded.contains(token) ? overlappingExpanded.at(token) : token;
            });
            require(simplifyNativeExpression(restored, {{"#payload", NativeType::Integer}}) ==
                        simplifyNativeExpression(overlappingOriginal[i], {{"#payload", NativeType::Integer}}),
                    "Incremental updates preserve overlapping arithmetic trees");
        }
        auto noDepth = original;
        require(extractNativeCommonExpressions(
                    noDepth, [] { return "#unused"; }, 128, 5, 0)
                        .empty() &&
                    noDepth == original,
                "Decoder sharing respects the dependency-depth budget without changing expressions");
        std::map<std::string, size_t> helperDepths;
        for (const auto& [name, expression] : helpers) {
            size_t depth = 1;
            rewriteNativeTokens(expression, [&](const auto& token) {
                if (helperDepths.contains(token))
                    depth = std::max(depth, helperDepths.at(token) + 1);
                return token;
            });
            require(depth <= 3, "Shared helper dependency chains stay bounded");
            helperDepths[name] = depth;
        }
        std::vector<std::string> batch;
        while (batch.size() < 1024)
            batch.insert(batch.end(), original.begin(), original.end());
        auto serial = batch, parallel = batch;
        jsonuic::Options serialOptions, parallelOptions;
        serialOptions.workerCount = 1;
        parallelOptions.workerCount = 4;
        const auto caller = std::this_thread::get_id();
        bool sawParallel = false;
        parallelOptions.onProfile = [&](const char* name, bool entering) {
            require(std::this_thread::get_id() == caller, "Profile callbacks stay on the calling thread");
            sawParallel |= entering && std::string(name) == "Parallel batch";
        };
        size_t serialId = 0, parallelId = 0;
        const auto serialHelpers = extractNativeCommonExpressions(
            serial, [&] { return "#parallel_test" + std::to_string(serialId++); }, 8, 5, 3, serialOptions);
        const auto parallelHelpers = extractNativeCommonExpressions(
            parallel, [&] { return "#parallel_test" + std::to_string(parallelId++); }, 8, 5, 3,
            parallelOptions);
        require(serial == parallel && serialHelpers == parallelHelpers,
                "Parallel expression batches preserve helper selection and output ordering");
        require(sawParallel, "Large expression tests exercise worker threads");
        batch[1] = "(invalid syntax";
        require(extractNativeCommonExpressions(
                    batch, [] { return "#unused"; }, 8, 5, 3, parallelOptions)
                    .empty(),
                "Worker parse failures are joined and handled without partial output");
        std::cout << "Typed native expression analysis, precedence, casts and delimiter emission passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
