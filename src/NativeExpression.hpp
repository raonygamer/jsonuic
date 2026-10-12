#pragma once
#include "BindingOptimization.hpp"

namespace bedrock::jsonui::detail {
enum class NativeType { Unknown, Integer, Float, Boolean, String };
using NativeExpressionTypes = std::map<std::string, NativeType>;
NativeType nativeType(const Json& value);
// Parse native operator syntax independently of the source-language constant
// evaluator. Unknown expressions are retained; types must come from provenance.
std::string simplifyNativeExpression(const std::string& expression, const NativeExpressionTypes& types = {});
NativeType nativeExpressionType(const std::string& expression, const NativeExpressionTypes& types = {});
std::string nativeExpression(const std::string& expression);
void optimizeGeneratedExpressions(Context& context, Json& document, const GeneratedBindingTargets& targets,
                                  const NativeExpressionTypes& rawTypes, const BindingSourceOwners& owners);
} // namespace bedrock::jsonui::detail
