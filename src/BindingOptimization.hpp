#pragma once
#include "Internal.hpp"
#include <functional>

namespace jsonuic::detail {
using GeneratedBindingTargets = std::map<std::string, std::set<std::string>>;
using BindingSourceOwners = std::map<std::pair<std::string, std::string>, std::string>;
// Only compiler-generated bindings are eligible. Authored bindings and physical
// slot decoders retain their ordering, scope, conditions and source mappings.
std::string rewriteNativeTokens(const std::string& text,
                                const std::function<std::string(const std::string&)>& replace);
void compactBindingNames(Context& context, Module& module);
std::set<std::string> optimizeBindings(Json& document, const GeneratedBindingTargets& targets,
                                       BindingSourceOwners& owners, const Options& options = {});
} // namespace jsonuic::detail
