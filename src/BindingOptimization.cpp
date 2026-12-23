#include "BindingOptimization.hpp"
#include "NativeExpression.hpp"
#include <algorithm>
#include <cctype>
#include <functional>

namespace jsonuic::detail {
// Preserve quoted data and replace complete property/variable tokens only.
std::string rewriteNativeTokens(const std::string& text,
                                const std::function<std::string(const std::string&)>& replace) {
    std::string result;
    char quote = 0;
    bool escaped = false;
    for (size_t i = 0; i < text.size();) {
        const char ch = text[i];
        if (quote) {
            result += ch;
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == quote)
                quote = 0;
            ++i;
        } else if (ch == '\'' || ch == '"') {
            quote = ch;
            result += ch;
            ++i;
        } else if (ch == '#' || ch == '$') {
            size_t end = i + 1;
            while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) ||
                                         text[end] == '_' || text[end] == '.' || text[end] == ':'))
                ++end;
            result += replace(text.substr(i, end - i));
            i = end;
        } else {
            result += ch;
            ++i;
        }
    }
    return result;
}
void compactBindingNames(Context& context, Module& module) {
    ProfileScope profile(context.options, "Measure input and reserve names");
    const auto before = module.document.dump().size();
    std::set<std::string> reserved;
    std::function<void(const Json&)> collect = [&](const Json& value) {
        if (value.is_object())
            for (const auto& [key, child] : value.items()) {
                reserved.insert(key.substr(0, key.find("|default")));
                collect(child);
            }
        else if (value.is_array())
            for (const auto& child : value)
                collect(child);
        else if (value.is_string())
            rewriteNativeTokens(value.get<std::string>(), [&](const auto& token) {
                reserved.insert(token);
                return token;
            });
    };
    collect(module.document);
    profile.step("Allocate compact names");
    std::map<std::string, std::string> names;
    size_t next = 0;
    for (const auto& property : module.privateProperties) {
        std::string name;
        do {
            name = "#j" + std::to_string(next++);
        } while (reserved.contains(name));
        names[property] = name;
        reserved.insert(name);
    }
    // Preserve lexicographic initialization order among generated parameters.
    // Compiler literal locals retain their earlier names and initialization scope.
    size_t variableNext = 0, width = 1, capacity = 62;
    while (capacity < module.privateVariables.size() + reserved.size()) {
        ++width;
        capacity *= 62;
    }
    const std::string digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    for (const auto& variable : module.privateVariables) {
        std::string name;
        do {
            auto number = variableNext++;
            name.assign(width, '0');
            for (size_t i = width; i-- > 0;) {
                name[i] = digits[number % digits.size()];
                number /= digits.size();
            }
            name = "$t" + name;
        } while (reserved.contains(name));
        names[variable] = name;
        reserved.insert(name);
    }
    const auto rename = [&](const std::string& token) {
        return names.contains(token) ? names.at(token) : token;
    };
    std::function<Json(const Json&)> rewrite = [&](const Json& value) -> Json {
        if (value.is_object()) {
            Json result = Json::object();
            for (const auto& [key, child] : value.items())
                result[rewriteNativeTokens(key, rename)] = rewrite(child);
            return result;
        }
        if (value.is_array()) {
            Json result = Json::array();
            for (const auto& child : value)
                result.push_back(rewrite(child));
            return result;
        }
        if (value.is_string())
            return rewriteNativeTokens(value.get<std::string>(), rename);
        return value;
    };
    profile.step("Rewrite document");
    module.document = rewrite(module.document);
    profile.step("Remap source locations");
    for (auto& mapping : context.result.mappings) {
        std::string pointer;
        // Property bags, parameter defaults and parameterized control names.
        for (size_t i = 0; i < mapping.pointer.size();) {
            const auto end = mapping.pointer.find('/', i + 1);
            const auto part = mapping.pointer.substr(i + 1, end == std::string::npos ? end : end - i - 1);
            pointer += "/" + rewriteNativeTokens(part, rename);
            if (end == std::string::npos)
                break;
            i = end;
        }
        mapping.pointer = pointer;
    }
    profile.step("Collect statistics");
    context.result.optimizationStatistics["names"] = {
        {"renamed", names.size()},
        {"variables", module.privateVariables.size()},
        {"saved_bytes", before - module.document.dump().size()}};
}
namespace {
std::set<std::string> tokens(const std::string& text) {
    std::set<std::string> result;
    rewriteNativeTokens(text, [&](const auto& token) {
        result.insert(token);
        return token;
    });
    return result;
}
bool temporary(const std::string& target) {
    return target.starts_with("#jx_ref_");
}
bool typedLiteral(const std::string& name, const Json& node) {
    return (name.starts_with("$jx_transform_") || name.starts_with("$jx_fused_literal_")) &&
           node.contains(name) && (node[name].is_number() || node[name].is_string());
}
Json normalizedExpression(const std::string& expression, const Json& node) {
    std::map<std::string, std::string> canonical;
    Json values = Json::array();
    const auto text = rewriteNativeTokens(expression, [&](const auto& token) {
        if (!typedLiteral(token, node))
            return token;
        if (!canonical.contains(token)) {
            canonical[token] = "$literal_" + std::to_string(canonical.size());
            values.push_back(node[token]);
        }
        return canonical.at(token);
    });
    return Json::array({text, values});
}
std::string signature(const Json& binding, const Json& node) {
    auto result = binding;
    result.erase("target_property_name");
    result["source_property_name"] = normalizedExpression(binding["source_property_name"], node);
    return result.dump();
}
bool generated(const Json& binding, const std::set<std::string>& targets) {
    return binding.value("binding_type", "") == "view" &&
           targets.contains(binding.value("target_property_name", ""));
}
Json context(const Json& binding) {
    auto result = binding;
    result.erase("source_property_name");
    result.erase("target_property_name");
    return result;
}
bool uses(const Json& node, const std::string& name) {
    if (node.is_string())
        return tokens(node.get<std::string>()).contains(name);
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it)
            if (it.key() != "target_property_name" && uses(it.value(), name))
                return true;
    } else if (node.is_array())
        for (const auto& child : node)
            if (uses(child, name))
                return true;
    return false;
}
void removeUnusedImports(Json& node, const std::set<std::string>& targets) {
    auto& bindings = node["bindings"];
    Json retained = Json::array();
    for (const auto& binding : bindings) {
        const auto target = binding.value("target_property_name", "");
        if (!generated(binding, targets) || !temporary(target) || uses(node, target))
            retained.push_back(binding);
        else if (node.contains("property_bag"))
            node["property_bag"].erase(target);
    }
    bindings = std::move(retained);
}
void deduplicate(Json& node, const std::set<std::string>& targets) {
    std::map<std::string, std::string> seen, replacements;
    for (const auto& binding : node["bindings"]) {
        const auto target = binding.value("target_property_name", "");
        if (generated(binding, targets) && binding.contains("source_control_name")) {
            const auto key = signature(binding, node);
            if (!seen.contains(key) || (temporary(seen.at(key)) && !temporary(target)))
                seen[key] = target;
        }
    }
    Json retained = Json::array();
    for (const auto& binding : node["bindings"]) {
        const auto target = binding.value("target_property_name", "");
        if (generated(binding, targets) && temporary(target) && binding.contains("source_control_name")) {
            const auto key = signature(binding, node);
            if (seen.at(key) != target) {
                // An authored use of a reserved-looking name is outside this pass.
                bool authoredUse = false;
                for (const auto& authored : node["bindings"])
                    if (!generated(authored, targets) && uses(authored, target))
                        authoredUse = true;
                if (!authoredUse) {
                    replacements[target] = seen.at(key);
                    continue;
                }
            }
        }
        retained.push_back(binding);
    }
    for (auto& binding : retained)
        if (generated(binding, targets) && binding.contains("source_property_name"))
            binding["source_property_name"] = rewriteNativeTokens(
                binding["source_property_name"].get<std::string>(), [&](const auto& token) {
                    return replacements.contains(token) ? replacements.at(token) : token;
                });
    node["bindings"] = std::move(retained);
}
class Optimizer {
    Json& document;
    const GeneratedBindingTargets& targets;
    BindingSourceOwners& owners;
    std::set<std::string> names;
    size_t identifier = 0;
    std::set<std::string> created;
    std::string fresh(const std::string& prefix) {
        std::string name;
        do {
            name = prefix + std::to_string(identifier++);
        } while (names.contains(name));
        names.insert(name);
        created.insert(name);
        return name;
    }
    void collectNames(const Json& value) {
        if (value.is_string()) {
            auto found = tokens(value.get<std::string>());
            names.insert(found.begin(), found.end());
        } else if (value.is_object()) {
            for (auto it = value.begin(); it != value.end(); ++it) {
                names.insert(it.key());
                collectNames(it.value());
            }
        } else if (value.is_array())
            for (const auto& child : value)
                collectNames(child);
    }
    void fuse(const std::string& path, Json& node, const std::set<std::string>& generatedTargets) {
        std::map<std::string, Json> imports;
        std::map<std::string, size_t> usesPerImport;
        std::map<std::string, size_t> consumersPerImport;
        Json variables = Json::object();
        for (const auto& binding : node["bindings"])
            if (generated(binding, generatedTargets) &&
                temporary(binding.value("target_property_name", "")) &&
                binding.contains("source_control_name"))
                imports[binding["target_property_name"].get<std::string>()] = binding;
        for (const auto& binding : node["bindings"]) {
            std::set<std::string> consumed;
            rewriteNativeTokens(binding.value("source_property_name", ""), [&](const auto& token) {
                if (imports.contains(token)) {
                    ++usesPerImport[token];
                    consumed.insert(token);
                }
                return token;
            });
            for (const auto& token : consumed)
                ++consumersPerImport[token];
        }
        for (auto& binding : node["bindings"]) {
            if (!generated(binding, generatedTargets) || binding.contains("source_control_name"))
                continue;
            const auto expression = binding.value("source_property_name", "");
            const auto dependencies = tokens(expression);
            Json sourceContext;
            std::map<std::string, std::string> substitutions;
            std::map<std::string, Json> literals;
            std::set<std::string> sourceOwners;
            bool valid = true, hasImport = false;
            for (const auto& token : dependencies) {
                if (token.starts_with('$'))
                    continue; // Construction variables retain consumer scope.
                if (imports.contains(token)) {
                    const auto& source = imports.at(token);
                    const auto value = source["source_property_name"].get<std::string>();
                    // A shared calculation already has one producer. Inlining it
                    // repeatedly would undo CSE and multiply arithmetic work.
                    if (usesPerImport[token] > 1 && value.starts_with('(')) {
                        const auto cost = nativeExpressionCost(value);
                        // Small fanout can save transport bindings without copying
                        // an expensive shared calculation into every consumer.
                        if (usesPerImport[token] > 2 || consumersPerImport[token] != 2 || !cost ||
                            *cost > 6) {
                            valid = false;
                            break;
                        }
                    }
                    const auto scope = context(source);
                    if (!hasImport)
                        sourceContext = scope;
                    else if (sourceContext != scope) {
                        valid = false;
                        break;
                    }
                    hasImport = true;
                    // Keep imported arithmetic grouped, including its native type-preserving separators.
                    substitutions[token] = value;
                    const auto owner = owners.find({path, token});
                    sourceOwners.insert(owner == owners.end() ? "" : owner->second);
                } else if (token.starts_with("#jx_literal_") && node.contains("property_bag") &&
                           node["property_bag"].contains(token)) {
                    literals[token] = node["property_bag"][token];
                } else {
                    valid = false;
                    break;
                } // A local/native property cannot follow a foreign bag.
            }
            if (!valid || !hasImport)
                continue;
            // The final consumer must have the same scheduling as its imports.
            if (binding.value("binding_condition", "") != sourceContext.value("binding_condition", ""))
                continue;
            for (const auto& [token, value] : literals) {
                const auto variable = fresh("$jx_fused_literal_");
                variables[variable] = value;
                substitutions[token] = variable;
            }
            auto combined = rewriteNativeTokens(expression, [&](const auto& token) {
                return substitutions.contains(token) ? substitutions.at(token) : token;
            });
            // Replacing a token with an expression can introduce adjacent closing groups.
            // Literal types pick each group's separator: text must not gain "0".
            NativeExpressionTypes literalTypes;
            for (const auto& [token, value] : literals)
                literalTypes[substitutions.at(token)] = nativeType(value);
            combined = nativeExpression(combined, literalTypes);
            if (combined.size() > 131072)
                continue;
            const auto target = binding["target_property_name"].get<std::string>();
            binding = sourceContext;
            binding["source_property_name"] = combined;
            binding["target_property_name"] = target;
            if (sourceOwners.size() == 1 && !sourceOwners.begin()->empty())
                owners[{path, target}] = *sourceOwners.begin();
        }
        for (auto it = variables.begin(); it != variables.end(); ++it)
            node[it.key()] = it.value();
        removeUnusedImports(node, generatedTargets);
        if (node.contains("property_bag")) {
            std::vector<std::string> unused;
            for (auto it = node["property_bag"].begin(); it != node["property_bag"].end(); ++it)
                if (it.key().starts_with("#jx_literal_") && !uses(node, it.key()))
                    unused.push_back(it.key());
            for (const auto& key : unused)
                node["property_bag"].erase(key);
        }
    }
    struct Candidate {
        std::string path, target, owner;
        std::map<std::string, Json> literals;
    };
    void hoist() {
        std::map<std::string, std::vector<Candidate>> shared;
        std::map<std::string, std::set<std::string>> sourceProperties;
        for (const auto& [path, generatedTargets] : targets) {
            auto& node = document[Json::json_pointer(path)];
            for (const auto& binding : node["bindings"]) {
                const auto target = binding.value("target_property_name", "");
                const auto owner = owners.find({path, target});
                const auto expression = binding.value("source_property_name", "");
                if (!generated(binding, generatedTargets) || owner == owners.end() ||
                    !expression.starts_with('(') || binding.contains("binding_condition"))
                    continue;
                if (!sourceProperties.contains(owner->second)) {
                    auto& source = document[Json::json_pointer(owner->second)];
                    auto& properties = sourceProperties[owner->second];
                    for (const auto& value : source.value("bindings", Json::array()))
                        properties.insert(value.value("target_property_name", ""));
                    if (source.contains("property_bag"))
                        for (auto it = source["property_bag"].begin(); it != source["property_bag"].end();
                             ++it)
                            properties.insert(it.key());
                }
                const auto& properties = sourceProperties.at(owner->second);
                Candidate candidate{path, target, owner->second, {}};
                bool valid = true;
                for (const auto& token : tokens(expression)) {
                    if (token.starts_with('#')) {
                        if (!properties.contains(token))
                            valid = false;
                    } else if (typedLiteral(token, node)) {
                        candidate.literals[token] = node[token];
                    } else
                        valid = false;
                }
                if (!valid)
                    continue; // Hoist only proven pack-group data and compiler-owned typed literals.
                const auto key =
                    Json::array({owner->second, context(binding), normalizedExpression(expression, node)})
                        .dump();
                shared[key].push_back(std::move(candidate));
            }
        }
        for (const auto& [key, candidates] : shared) {
            std::set<std::string> controls;
            for (const auto& candidate : candidates)
                controls.insert(candidate.path);
            if (controls.size() < 2)
                continue; // Local duplicate imports were already removed without a new binding.
            const auto& first = candidates.front();
            auto& firstNode = document[Json::json_pointer(first.path)];
            auto& source = document[Json::json_pointer(first.owner)];
            auto original = *std::find_if(
                firstNode["bindings"].begin(), firstNode["bindings"].end(), [&](const auto& binding) {
                    return binding.value("target_property_name", "") == first.target;
                });
            std::map<std::string, std::string> substitutions;
            for (const auto& [token, value] : first.literals) {
                const auto variable = fresh("$jx_shared_literal_");
                source[variable] = value;
                substitutions[token] = variable;
            }
            const auto property = fresh("#jx_shared_");
            source["bindings"].push_back(
                {{"binding_type", "view"},
                 {"source_property_name",
                  rewriteNativeTokens(original["source_property_name"].get<std::string>(),
                                      [&](const auto& token) {
                                          return substitutions.contains(token) ? substitutions.at(token)
                                                                               : token;
                                      })},
                 {"target_property_name", property}});
            source["property_bag"][property] = 0;
            for (const auto& candidate : candidates) {
                auto& node = document[Json::json_pointer(candidate.path)];
                for (auto& binding : node["bindings"])
                    if (binding.value("target_property_name", "") == candidate.target)
                        binding["source_property_name"] = property;
            }
        }
    }

public:
    Optimizer(Json& document, const GeneratedBindingTargets& targets, BindingSourceOwners& owners)
        : document(document), targets(targets), owners(owners) {
        collectNames(document);
    }
    const std::set<std::string>& createdNames() const {
        return created;
    }
    void run(const Options& options) {
        ProfileScope profile(options, "Deduplicate bindings");
        for (const auto& [path, generatedTargets] : targets)
            deduplicate(document[Json::json_pointer(path)], generatedTargets);
        profile.step("Hoist common expressions (before fusion)");
        hoist();
        profile.step("Fuse bindings");
        for (const auto& [path, generatedTargets] : targets)
            fuse(path, document[Json::json_pointer(path)], generatedTargets);
        profile.step("Hoist common expressions (after fusion)");
        hoist();
    }
};
} // namespace
std::set<std::string> optimizeBindings(Json& document, const GeneratedBindingTargets& targets,
                                       BindingSourceOwners& owners, const Options& options) {
    ProfileScope profile(options, "Reserve names");
    Optimizer optimizer(document, targets, owners);
    profile.step("Rewrite bindings");
    optimizer.run(options);
    return optimizer.createdNames();
}
} // namespace jsonuic::detail
