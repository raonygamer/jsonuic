#pragma once
#include "BindingOptimization.hpp"
#include <optional>

namespace jsonuic::detail {
enum class NativeType { Unknown, Integer, Float, Boolean, String };
using NativeExpressionTypes = std::map<std::string, NativeType>;
NativeType nativeType(const Json& value);
// Parse native operator syntax independently of the source-language constant
// evaluator. Unknown expressions are retained; types must come from provenance.
std::string simplifyNativeExpression(const std::string& expression, const NativeExpressionTypes& types = {});
NativeType nativeExpressionType(const std::string& expression, const NativeExpressionTypes& types = {});
std::string nativeExpression(const std::string& expression, const NativeExpressionTypes& types = {});
std::vector<std::pair<std::string, std::string>>
extractNativeCommonExpressions(std::vector<std::string>& expressions,
                               const std::function<std::string()>& fresh, size_t limit,
                               size_t compactTokenBytes = 0, size_t maxDepth = 3, const Options& options = {});
std::optional<size_t> nativeExpressionCost(const std::string& expression);
std::optional<std::string>
parameterizeNativeExpressions(const std::vector<std::string>& expressions,
                              const std::function<std::string(const std::vector<Json>&)>& hole);
void optimizeGeneratedExpressions(Context& context, Json& document, const GeneratedBindingTargets& targets,
                                  const NativeExpressionTypes& rawTypes, const BindingSourceOwners& owners);
} // namespace jsonuic::detail
