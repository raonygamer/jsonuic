#include "BindingOptimization.hpp"
#include "NativeExpression.hpp"
#include <algorithm>
#include <numeric>

namespace jsonuic::detail {
namespace {
std::set<std::string> properties(const std::string& expression) {
    std::set<std::string> result;
    rewriteNativeTokens(expression, [&](const auto& token) {
        if (token.starts_with('#'))
            result.insert(token);
        return token;
    });
    return result;
}
struct Control {
    std::string parent, name;
};
struct Use {
    std::string path;
    size_t index;
    std::set<std::string> inputs;
};
} // namespace
void placeDecoders(Context& context, Module& module, const std::vector<PayloadTransportGroup>& groups) {
    ProfileScope profile(context.options, "Measure input and collect controls");
    const auto before = module.document.dump().size();
    size_t moved = 0, fused = 0;
    std::map<std::string, Control> controls;
    std::function<void(const Json&, const std::string&, const std::string&, const std::string&)> collect;
    collect = [&](const Json& body, const std::string& path, const std::string& parent,
                  const std::string& name) {
        if (!body.is_object())
            return;
        controls[path] = {parent, name.substr(0, name.find('@'))};
        if (body.contains("controls") && body["controls"].is_array())
            for (size_t i = 0; i < body["controls"].size(); ++i) {
                const auto& entry = body["controls"][i];
                if (entry.is_object() && entry.size() == 1)
                    collect(entry.begin().value(),
                            path + "/controls/" + std::to_string(i) + "/" + pointerKey(entry.begin().key()),
                            path, entry.begin().key());
            }
    };
    for (const auto& [name, body] : module.document.items())
        collect(body, "/" + pointerKey(name), "", "");
    profile.step("Resolve static inheritance");
    // Follow single, empty local inheritance instances. Dynamic references,
    // overrides and reused definitions keep independent ancestry; never guess
    // the internal tree of an external factory or scrolling template.
    std::map<std::string, std::string> definitions;
    const auto space = module.document.value("namespace", "");
    for (const auto& [name, body] : module.document.items())
        if (body.is_object()) {
            const auto bare = name.substr(0, name.find('@'));
            definitions[bare] = "/" + pointerKey(name);
            if (!space.empty())
                definitions[space + "." + bare] = "/" + pointerKey(name);
        }
    std::map<std::string, std::vector<std::string>> instances;
    std::set<std::string> escaped;
    std::function<void(const Json&)> references = [&](const Json& value) {
        if (value.is_object()) {
            for (const auto& [key, child] : value.items())
                references(child);
        } else if (value.is_array()) {
            for (const auto& child : value)
                references(child);
        } else if (value.is_string() && definitions.contains(value.get<std::string>()))
            escaped.insert(definitions.at(value.get<std::string>()));
    };
    references(module.document);
    for (const auto& [path, control] : controls) {
        const auto key = path.substr(path.rfind('/') + 1);
        const auto at = key.find('@');
        if (at != std::string::npos && definitions.contains(key.substr(at + 1)))
            instances[definitions.at(key.substr(at + 1))].push_back(path);
    }
    for (const auto& [definition, uses] : instances) {
        if (uses.size() != 1 || escaped.contains(definition) || controls.at(uses[0]).name.empty() ||
            !module.document[Json::json_pointer(uses[0])].empty())
            continue;
        bool cycle = false;
        for (auto p = uses[0]; !p.empty(); p = controls.at(p).parent)
            cycle |= p == definition;
        if (!cycle)
            controls[definition] = {uses[0], controls.at(uses[0]).name};
    }
    profile.step("Process decoder owners");
    std::set<std::string> owners;
    for (const auto& group : groups)
        owners.insert(group.ownerPath);
    for (const auto& ownerPath : owners) {
        ProfileScope ownerProfile(context.options, "Build dependency graph");
        auto& owner = module.document[Json::json_pointer(ownerPath)];
        if (!owner.contains("bindings") || !controls.contains(ownerPath))
            continue;
        const auto ownerName = controls.at(ownerPath).name;
        if (ownerName.empty())
            continue;
        const auto original = owner["bindings"];
        struct Node {
            std::string property;
            size_t index;
            std::set<std::string> inputs;
            bool movable;
        };
        std::vector<Node> nodes;
        std::map<std::string, size_t> byName;
        for (size_t i = 0; i < original.size(); ++i) {
            const auto& binding = original[i];
            const auto target = binding.value("target_property_name", "");
            if (target.empty())
                continue;
            // Imported payloads participate in scope constraints but never move.
            const bool eligible = module.privateProperties.contains(target) && binding.size() == 3 &&
                                  binding.value("binding_type", "") == "view" &&
                                  !binding.contains("source_control_name") &&
                                  binding.value("source_property_name", "").find('$') == std::string::npos;
            if (byName.contains(target)) {
                nodes[byName.at(target)].movable = false;
                continue;
            }
            byName[target] = nodes.size();
            nodes.push_back({target, i, properties(binding.value("source_property_name", "")), eligible});
        }
        if (nodes.empty())
            continue;
        std::vector<size_t> parent(nodes.size());
        std::iota(parent.begin(), parent.end(), 0);
        std::function<size_t(size_t)> root = [&](size_t n) {
            return parent[n] == n ? n : parent[n] = root(parent[n]);
        };
        const auto uniteInputs = [&](const auto& inputs) {
            std::optional<size_t> first;
            for (const auto& property : inputs)
                if (byName.contains(property)) {
                    const auto n = root(byName.at(property));
                    if (first)
                        parent[n] = root(*first);
                    else
                        first = n;
                }
        };
        for (const auto& node : nodes)
            if (node.movable)
                uniteInputs(node.inputs);
        ownerProfile.step("Analyze consumers and escapes");
        std::vector<Use> uses;
        std::set<std::string> pinned;
        // Only explicit bindings with a proven owner are relocation candidates.
        // All other reads (including variables, authored metadata and opaque
        // arrays) conservatively pin the referenced properties to the owner.
        std::function<void(const Json&, const std::string&)> escape;
        escape = [&](const Json& value, const std::string& key) {
            if (value.is_object()) {
                for (const auto& [k, child] : value.items())
                    if (k != "target_property_name" && k != "property_bag" && k != "controls")
                        escape(child, k);
            } else if (value.is_array())
                for (const auto& child : value)
                    escape(child, key);
            else if (value.is_string())
                for (const auto& property : properties(value.get<std::string>()))
                    if (byName.contains(property))
                        pinned.insert(property);
        };
        for (const auto& [path, control] : controls) {
            const auto& body = module.document[Json::json_pointer(path)];
            for (const auto& [key, value] : body.items())
                if (key != "bindings" && key != "controls")
                    escape(value, key);
            if (!body.contains("bindings"))
                continue;
            if (!body["bindings"].is_array()) {
                for (const auto& node : nodes)
                    pinned.insert(node.property);
                continue;
            }
            for (size_t i = 0; i < body["bindings"].size(); ++i) {
                const auto& binding = body["bindings"][i];
                if (!binding.is_object()) {
                    for (const auto& node : nodes)
                        pinned.insert(node.property);
                    continue;
                }
                const auto target = binding.value("target_property_name", "");
                if (path == ownerPath && byName.contains(target) && nodes[byName.at(target)].movable)
                    continue;
                const auto inputs = properties(binding.value("source_property_name", ""));
                const bool explicitOwner = binding.value("source_control_name", "") == ownerName;
                const bool localOwner = path == ownerPath && !binding.contains("source_control_name");
                if (binding.value("binding_type", "") == "view" && !binding.contains("binding_condition") &&
                    !binding.value("resolve_sibling_scope", false) && (explicitOwner || localOwner) &&
                    !inputs.empty()) {
                    uniteInputs(inputs);
                    uses.push_back({path, i, inputs});
                } else
                    escape(binding, "");
            }
        }
        ownerProfile.step("Solve placement constraints");
        std::map<size_t, std::set<std::string>> sinks;
        std::map<size_t, std::set<size_t>> dependents;
        std::set<size_t> fixed;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto id = root(i);
            if (!nodes[i].movable || pinned.contains(nodes[i].property))
                fixed.insert(id);
            for (const auto& input : nodes[i].inputs)
                if (byName.contains(input)) {
                    if (root(byName.at(input)) != id)
                        dependents[root(byName.at(input))].insert(id);
                }
        }
        const auto constrain = [&](const std::set<std::string>& inputs) {
            bool unknown = false;
            for (const auto& input : inputs)
                unknown |= !byName.contains(input);
            if (unknown)
                for (const auto& input : inputs)
                    if (byName.contains(input))
                        fixed.insert(root(byName.at(input)));
        };
        for (const auto& node : nodes)
            constrain(node.inputs);
        for (const auto& use : uses) {
            constrain(use.inputs);
            for (const auto& input : use.inputs)
                if (byName.contains(input))
                    sinks[root(byName.at(input))].insert(use.path);
        }
        const auto common = [&](std::string a, std::string b) {
            if (a == ownerPath || b == ownerPath)
                return ownerPath;
            std::set<std::string> ancestors;
            for (auto p = a; !p.empty(); p = controls.at(p).parent)
                ancestors.insert(p);
            for (auto p = b; !p.empty(); p = controls.at(p).parent)
                if (ancestors.contains(p))
                    return p;
            return ownerPath; // Separate definitions have no proven static ancestor.
        };
        std::map<size_t, std::string> destinations;
        std::set<size_t> visiting;
        std::function<std::string(size_t)> locate = [&](size_t id) -> std::string {
            if (destinations.contains(id))
                return destinations.at(id);
            if (fixed.contains(id) || !visiting.insert(id).second)
                return destinations[id] = ownerPath;
            std::string result;
            const auto add = [&](const std::string& path) {
                result = result.empty() ? path : common(result, path);
            };
            for (const auto& path : sinks[id])
                add(path);
            for (const auto dependent : dependents[id])
                add(locate(dependent));
            if (result.empty())
                result = ownerPath;
            // A definition's runtime instance name may differ from its key. A
            // single control can still decode locally without naming that scope.
            if (result != ownerPath && controls.at(result).name.empty() &&
                (sinks[id].size() != 1 || *sinks[id].begin() != result || !dependents[id].empty()))
                result = ownerPath;
            const auto& body = module.document[Json::json_pointer(result)];
            if (body.contains("modifications") || body.contains("variables") ||
                (result.substr(result.rfind('/') + 1).find('@') != std::string::npos &&
                 !body.contains("bindings")))
                result = ownerPath;
            visiting.erase(id);
            return destinations[id] = result;
        };
        for (size_t i = 0; i < nodes.size(); ++i)
            locate(root(i));
        const auto inputScope = [&](const std::set<std::string>& inputs) {
            for (const auto& input : inputs)
                if (byName.contains(input))
                    return destinations.at(root(byName.at(input)));
            return ownerPath;
        };
        const auto scope = [&](Json& binding, const std::string& consumer, const std::string& source) {
            binding.erase("source_control_name");
            binding.erase("resolve_ancestor_scope");
            binding.erase("resolve_sibling_scope");
            if (consumer != source) {
                binding["source_control_name"] = controls.at(source).name;
                binding["resolve_ancestor_scope"] = true;
            }
        };
        ownerProfile.step("Rewrite consumer scopes");
        std::map<std::string, Json> output;
        std::map<std::string, std::string> mapping;
        std::map<std::pair<std::string, size_t>, Json> replacements;
        for (const auto& use : uses) {
            auto binding = module.document[Json::json_pointer(use.path)]["bindings"][use.index];
            const auto source = inputScope(use.inputs);
            if (source != ownerPath) {
                scope(binding, use.path, source);
                replacements[{use.path, use.index}] = binding;
            }
        }
        // All decoders in a component with one binding consumer can be pasted
        // directly into it when their upstream scope agrees and no internal edge
        // exists. Preserve the exact arithmetic grouping and input bag.
        ownerProfile.step("Fuse single-consumer decoders");
        std::set<size_t> eliminated;
        for (const auto& [id, destination] : destinations) {
            if (destination == ownerPath || !dependents[id].empty())
                continue;
            std::vector<const Use*> consumers;
            for (const auto& use : uses)
                for (const auto& input : use.inputs)
                    if (byName.contains(input) && root(byName.at(input)) == id) {
                        consumers.push_back(&use);
                        break;
                    }
            if (consumers.size() != 1 || consumers[0]->path != destination)
                continue;
            std::map<std::string, std::string> expressions;
            std::string upstream;
            bool valid = true;
            for (size_t i = 0; i < nodes.size(); ++i)
                if (root(i) == id) {
                    const auto source = inputScope(nodes[i].inputs);
                    if (!nodes[i].movable || (!upstream.empty() && upstream != source))
                        valid = false;
                    for (const auto& input : nodes[i].inputs)
                        if (byName.contains(input) && root(byName.at(input)) == id)
                            valid = false;
                    upstream = source;
                    expressions[nodes[i].property] = original[nodes[i].index]["source_property_name"];
                }
            if (!valid || expressions.empty())
                continue;
            const auto& use = *consumers[0];
            auto binding = module.document[Json::json_pointer(use.path)]["bindings"][use.index];
            binding["source_property_name"] =
                nativeExpression(rewriteNativeTokens(binding["source_property_name"], [&](const auto& token) {
                    return expressions.contains(token) ? expressions.at(token) : token;
                }));
            scope(binding, destination, upstream);
            replacements[{use.path, use.index}] = binding;
            for (size_t i = 0; i < nodes.size(); ++i)
                if (root(i) == id) {
                    eliminated.insert(i);
                    mapping[ownerPath + "/bindings/" + std::to_string(nodes[i].index)] =
                        use.path + "/bindings/" + std::to_string(use.index);
                    ++fused;
                }
        }
        ownerProfile.step("Move decoders and rebuild bindings");
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto destination = destinations.at(root(i));
            if (destination == ownerPath || !nodes[i].movable || eliminated.contains(i))
                continue;
            auto binding = original[nodes[i].index];
            scope(binding, destination, inputScope(nodes[i].inputs));
            if (!output.contains(destination))
                output[destination] = Json::array();
            mapping[ownerPath + "/bindings/" + std::to_string(nodes[i].index)] =
                destination + "/bindings/" + std::to_string(output[destination].size());
            output[destination].push_back(binding);
            ++moved;
        }
        for (const auto& [path, control] : controls) {
            auto& body = module.document[Json::json_pointer(path)];
            if (!body.contains("bindings") || !body["bindings"].is_array())
                continue;
            auto result = output.contains(path) ? output[path] : Json::array();
            for (size_t i = 0; i < body["bindings"].size(); ++i) {
                const auto old = path + "/bindings/" + std::to_string(i);
                if (path == ownerPath && mapping.contains(old))
                    continue;
                mapping[old] = path + "/bindings/" + std::to_string(result.size());
                const auto replacement = replacements.find({path, i});
                result.push_back(replacement == replacements.end() ? body["bindings"][i]
                                                                   : replacement->second);
            }
            output[path] = result;
        }
        // Controls receiving decoders may previously have had no binding array.
        for (const auto& [path, bindings] : output)
            module.document[Json::json_pointer(path)]["bindings"] = bindings;
        ownerProfile.step("Relocate property bags");
        for (size_t i = 0; i < nodes.size(); ++i)
            if (destinations.at(root(i)) != ownerPath && owner.contains("property_bag") &&
                owner["property_bag"].contains(nodes[i].property)) {
                const auto initial = owner["property_bag"][nodes[i].property];
                if (!eliminated.contains(i))
                    module.document[Json::json_pointer(destinations.at(root(i)))]["property_bag"]
                                   [nodes[i].property] = initial;
                owner["property_bag"].erase(nodes[i].property);
            }
        ownerProfile.step("Remap source locations");
        std::map<std::string, std::string> propertyMappings;
        std::set<std::string> eliminatedBindings;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto binding = ownerPath + "/bindings/" + std::to_string(nodes[i].index);
            if (eliminated.contains(i))
                eliminatedBindings.insert(binding);
            if (destinations.at(root(i)) != ownerPath)
                propertyMappings.emplace(ownerPath + "/property_bag/" + pointerKey(nodes[i].property),
                                         eliminated.contains(i)
                                             ? mapping.at(binding)
                                             : destinations.at(root(i)) + "/property_bag/" +
                                                   pointerKey(nodes[i].property));
        }
        for (auto& source : context.result.mappings) {
            if (const auto found = propertyMappings.find(source.pointer); found != propertyMappings.end())
                source.pointer = found->second;
            const auto at = source.pointer.rfind("/bindings/");
            if (at == std::string::npos)
                continue;
            const auto end = source.pointer.find('/', at + 10);
            const auto key = source.pointer.substr(0, end);
            if (mapping.contains(key)) {
                auto target = mapping.at(key);
                // Fused mappings point through a consumer whose index may shift.
                if (key.starts_with(ownerPath + "/bindings/") &&
                    !target.starts_with(ownerPath + "/bindings/") && mapping.contains(target) &&
                    target != mapping.at(target) && eliminatedBindings.contains(key))
                    target = mapping.at(target);
                source.pointer = target + (end == std::string::npos ? "" : source.pointer.substr(end));
            }
        }
    }
    profile.step("Collect statistics");
    const auto after = module.document.dump().size();
    context.result.optimizationStatistics["placement"] = {
        {"moved_decoders", moved},
        {"fused_decoders", fused},
        {"saved_bytes", before > after ? before - after : 0}};
}
} // namespace jsonuic::detail
