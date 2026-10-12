#pragma once
#include "Internal.hpp"

namespace bedrock::jsonui::detail {
using GeneratedBindingTargets = std::map<std::string, std::set<std::string>>;
using BindingSourceOwners = std::map<std::pair<std::string, std::string>, std::string>;
// Only compiler-generated bindings are eligible. Authored bindings and physical
// slot decoders retain their ordering, scope, conditions and source mappings.
void optimizeBindings(Json& document, const GeneratedBindingTargets& targets, BindingSourceOwners owners);
} // namespace bedrock::jsonui::detail
