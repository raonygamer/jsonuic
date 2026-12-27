#include "BindingOptimization.hpp"
#include "NativeExpression.hpp"
#include <algorithm>
#include <limits>
#include <unordered_map>

namespace jsonuic::detail {
namespace {
struct Candidate {
    std::string path, key;
    Json body;
    std::unordered_map<std::string, std::string> normalizedPaths;
};
std::string inheritance(const std::string& key) {
    const auto at = key.find('@');
    return at == std::string::npos ? "" : key.substr(at + 1);
}
bool protectedTree(const Json& node) {
    if (node.is_object()) {
        if (node.contains("modifications"))
            return true;
        if (const auto bindings = node.find("bindings"); bindings != node.end())
            for (const auto& binding : *bindings)
                if (binding.is_object() && binding.contains("target_property_name") &&
                    binding["target_property_name"].is_string() &&
                    binding["target_property_name"] == "#jx_payload")
                    return true;
        for (const auto& child : node)
            if (protectedTree(child))
                return true;
    } else if (node.is_array())
        for (const auto& child : node)
            if (protectedTree(child))
                return true;
    return false;
}
void declaredNames(const Json& node, const std::set<std::string>& owned, std::set<std::string>& found) {
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (owned.contains(it.key()))
                found.insert(it.key());
            if (it.key() == "target_property_name" && it.value().is_string() &&
                owned.contains(it.value().get<std::string>()))
                found.insert(it.value().get<std::string>());
            declaredNames(it.value(), owned, found);
        }
    } else if (node.is_array())
        for (const auto& child : node)
            declaredNames(child, owned, found);
}
Candidate normalize(const Json& body, const std::string& path, const std::string& key,
                    const std::set<std::string>& owned, const std::set<std::string>& reserved) {
    std::set<std::string> declared;
    declaredNames(body, owned, declared);
    std::map<std::string, std::string> names;
    size_t next = 0;
    const auto rename = [&](const std::string& name) {
        if (!declared.contains(name))
            return name;
        if (!names.contains(name)) {
            std::string replacement;
            do {
                replacement = name.starts_with('$') ? "$__jx_0_literal_" + std::to_string(next++)
                                                    : "#__jx_tree_local_" + std::to_string(next++);
            } while (reserved.contains(replacement));
            names[name] = replacement;
        }
        return names.at(name);
    };
    Candidate result{path, key, Json(), {}};
    std::function<Json(const Json&, const std::string&, const std::string&, bool)> visit;
    visit = [&](const Json& value, const std::string& original, const std::string& normalized,
                bool literal) -> Json {
        result.normalizedPaths[original] = normalized;
        if (value.is_object()) {
            Json copy = Json::object();
            for (auto it = value.begin(); it != value.end(); ++it) {
                const auto name = rename(it.key());
                // Compiler literal storage contains data, even when a string resembles a property token.
                const bool data = declared.contains(it.key()) &&
                                  (it.key().starts_with("#jx_literal_") || it.key().starts_with('$'));
                copy[name] = visit(it.value(), original + "/" + pointerKey(it.key()),
                                   normalized + "/" + pointerKey(name), data);
            }
            return copy;
        }
        if (value.is_array()) {
            Json copy = Json::array();
            for (size_t index = 0; index < value.size(); ++index)
                copy.push_back(visit(value[index], original + "/" + std::to_string(index),
                                     normalized + "/" + std::to_string(index), literal));
            return copy;
        }
        if (value.is_string() && !literal)
            return rewriteNativeTokens(value.get<std::string>(), rename);
        return value;
    };
    result.body = visit(body, "", "", false);
    return result;
}
// Dictionary layout, array arity, storage keys and control type are structural.
// A controls entry's name/base is an ordinary native parseName parameter.
void appendShape(std::string& result, const Json& value, bool namedControl = false,
                 const std::string& field = {}) {
    if (value.is_object()) {
        result += '{';
        if (namedControl && value.size() == 1) {
            result += inheritance(value.begin().key()).empty() ? "\"control\":" : "\"control@base\":";
            appendShape(result, value.begin().value());
        } else {
            std::vector<Json::const_iterator> entries;
            entries.reserve(value.size());
            for (auto it = value.begin(); it != value.end(); ++it)
                entries.push_back(it);
            std::sort(entries.begin(), entries.end(),
                      [](const auto& a, const auto& b) { return a.key() < b.key(); });
            bool first = true;
            for (const auto& it : entries) {
                if (!first)
                    result += ',';
                first = false;
                result += Json(it.key()).dump();
                result += ':';
                appendShape(result, it.value(), false, it.key());
            }
        }
        result += '}';
    } else if (value.is_array()) {
        result += '[';
        bool first = true;
        for (const auto& child : value) {
            if (!first)
                result += ',';
            first = false;
            appendShape(result, child, field == "controls");
        }
        result += ']';
    } else if (field == "type" || field == "anim_type" || field == "variables") {
        result += value.dump();
    } else {
        result += '"';
        result += value.type_name();
        if (value.is_number_float())
            result += ":float";
        result += '"';
    }
}
struct Location {
    std::string path;
    bool parameter = false;
};
class Unifier {
public:
    std::string prefix;
    std::vector<Json> overrides;
    Json defaults = Json::object();
    std::vector<std::unordered_map<std::string, Location>> locations;
    std::map<std::string, std::string> parameters;
    const std::set<std::string>& reserved;
    size_t next = 0;
    bool valid = true;
    Unifier(std::string prefix, size_t count, const std::set<std::string>& reserved)
        : prefix(std::move(prefix)), overrides(count, Json::object()), locations(count), reserved(reserved) {}
    Json hole(const std::vector<Json>& values, const std::vector<std::string>& paths, bool whole = false) {
        const auto& first = values.front();
        if ((first.is_structured() && !whole) || first.is_null()) {
            valid = false;
            return first;
        }
        for (const auto& value : values)
            if (value.is_string() && value.get_ref<const std::string&>().starts_with('$')) {
                valid = false;
                return first; // Keep aliases in their original construction scope.
            }
        const auto signature = Json(values).dump();
        std::string name;
        if (parameters.contains(signature))
            name = parameters.at(signature);
        else {
            do {
                name = prefix + "_p" + std::to_string(next++);
            } while (reserved.contains(name));
            parameters[signature] = name;
            defaults[name + "|default"] = first;
            for (size_t i = 0; i < values.size(); ++i)
                overrides[i][name] = values[i];
        }
        for (size_t i = 0; i < paths.size(); ++i)
            locations[i][paths[i]] = {"/" + pointerKey(name), true};
        return name;
    }
    size_t deriveOffsets(Json& common) {
        if (overrides.size() < 3)
            return 0;
        std::vector<std::string> columns;
        for (const auto& [signature, name] : parameters) {
            bool integers = true;
            for (const auto& args : overrides) {
                const auto& value = args.at(name);
                if (!value.is_number_integer() ||
                    (value.is_number_unsigned() && value.get<uint64_t>() > INT32_MAX) ||
                    value.get<int64_t>() < INT32_MIN || value.get<int64_t>() > INT32_MAX)
                    integers = false;
            }
            if (integers)
                columns.push_back(name);
        }
        std::sort(columns.begin(), columns.end());
        size_t removed = 0;
        for (size_t i = 0; i < columns.size(); ++i) {
            const auto& target = columns[i];
            for (size_t j = 0; j < i; ++j) {
                const auto& source = columns[j];
                if (!overrides.front().contains(source))
                    continue;
                const auto delta =
                    overrides.front()[target].get<int64_t>() - overrides.front()[source].get<int64_t>();
                if (delta <= INT32_MIN || delta > INT32_MAX)
                    continue;
                bool matches = true;
                for (const auto& args : overrides)
                    matches &= args[target].get<int64_t>() - args[source].get<int64_t>() == delta;
                if (!matches)
                    continue;
                const auto expression = "(" + source + (delta < 0 ? " - " : " + ") +
                                        std::to_string(delta < 0 ? -delta : delta) + ")";
                std::function<void(Json&)> replace = [&](Json& value) {
                    if (value.is_object() || value.is_array()) {
                        for (auto& child : value)
                            replace(child);
                    } else if (value.is_string()) {
                        auto text = rewriteNativeTokens(value.get<std::string>(), [&](const auto& token) {
                            return token == target ? expression : token;
                        });
                        value = text.starts_with('(') ? nativeExpression(text) : text;
                    }
                };
                replace(common);
                defaults.erase(target + "|default");
                for (auto& args : overrides)
                    args.erase(target);
                for (auto& mapping : locations)
                    for (auto& [path, location] : mapping)
                        if (location.parameter && location.path == "/" + pointerKey(target))
                            location.path = "/" + pointerKey(source);
                ++removed;
                break;
            }
        }
        return removed;
    }
    Json hole(const std::vector<const Json*>& values, const std::vector<std::string>& paths,
              bool whole = false) {
        std::vector<Json> column;
        column.reserve(values.size());
        for (const auto* value : values)
            column.push_back(*value);
        return hole(column, paths, whole);
    }
    Json build(const std::vector<const Json*>& values, const std::vector<std::string>& paths,
               const std::string& output = "", bool namedControl = false, const std::string& field = {}) {
        for (size_t i = 0; i < paths.size(); ++i)
            locations[i][paths[i]] = {output, false};
        const auto& first = *values.front();
        if (std::all_of(values.begin(), values.end(), [&](const auto& value) { return *value == first; }))
            return first;
        if (first.is_object()) {
            // The game puts an item's number in #item_id_aux while it loads the definitions,
            // before variables exist, so the #item_name beside it has to stay literal. Pass the
            // whole bag instead.
            if (first.contains("#item_id_aux") && first.contains("#item_name")) {
                for (const auto* value : values)
                    for (const auto& entry : *value)
                        valid &= !entry.is_string() || !entry.get_ref<const std::string&>().starts_with('$');
                valid &= field == "property_bag";
                return valid ? hole(values, paths, true) : first;
            }
            Json result = Json::object();
            if (namedControl && first.size() == 1) {
                std::vector<Json> names, bases;
                std::vector<const Json*> bodies;
                std::vector<std::string> bodyPaths;
                for (size_t i = 0; i < values.size(); ++i) {
                    const auto key = values[i]->begin().key();
                    names.push_back(key.substr(0, key.find('@')));
                    bases.push_back(inheritance(key));
                    bodies.push_back(&values[i]->begin().value());
                    bodyPaths.push_back(paths[i] + "/" + pointerKey(key));
                }
                const auto parameter = [&](const std::vector<Json>& parts) {
                    return std::all_of(parts.begin(), parts.end(),
                                       [&](const auto& value) { return value == parts.front(); })
                               ? parts.front().get<std::string>()
                               : hole(parts, paths).get<std::string>();
                };
                auto key = parameter(names);
                if (!bases.front().get<std::string>().empty())
                    key += "@" + parameter(bases);
                result[key] = build(bodies, bodyPaths, output + "/" + pointerKey(key));
                return result;
            }
            for (auto it = first.begin(); it != first.end(); ++it) {
                std::vector<const Json*> children;
                children.reserve(values.size());
                std::vector<std::string> childPaths;
                for (size_t i = 0; i < values.size(); ++i) {
                    children.push_back(&values[i]->at(it.key()));
                    childPaths.push_back(paths[i] + "/" + pointerKey(it.key()));
                }
                if (output.empty() && it.key().starts_with('$') &&
                    !std::all_of(children.begin(), children.end(),
                                 [&](const auto& value) { return *value == *children.front(); })) {
                    // Existing top-level variables are already parameters. Preserve
                    // their exact names, alias scope and native initialization order.
                    defaults[it.key().ends_with("|default") ? it.key() : it.key() + "|default"] =
                        *children.front();
                    for (size_t i = 0; i < values.size(); ++i) {
                        overrides[i][it.key()] = *children[i];
                        locations[i][childPaths[i]] = {"/" + pointerKey(it.key()), true};
                    }
                } else
                    result[it.key()] =
                        build(children, childPaths, output + "/" + pointerKey(it.key()), false, it.key());
            }
            return result;
        }
        if (first.is_array()) {
            // Native layout/grid readers resolve the whole property, then read
            // raw axes. A parameter inside an axis array would remain a string.
            // UIResolvedDef::getAsColor reads color, text_color, background_color
            // and every other *_color channel the same way: a "$p" element reads
            // as 0, so a parameterized channel draws black.
            if (field == "size" || field == "min_size" || field == "max_size" || field == "offset" ||
                field == "grid_position" || field == "grid_dimensions" || field == "color" ||
                field.ends_with("_color"))
                return hole(values, paths, true);
            Json result = Json::array();
            for (size_t index = 0; index < first.size(); ++index) {
                std::vector<const Json*> children;
                children.reserve(values.size());
                std::vector<std::string> childPaths;
                for (size_t i = 0; i < values.size(); ++i) {
                    children.push_back(&(*values[i])[index]);
                    childPaths.push_back(paths[i] + "/" + std::to_string(index));
                }
                result.push_back(
                    build(children, childPaths, output + "/" + std::to_string(index), field == "controls"));
            }
            return result;
        }
        if (field == "source_property_name" && first.is_string()) {
            std::vector<std::string> expressions;
            for (const auto& value : values)
                expressions.push_back(value->get<std::string>());
            const auto shared = parameterizeNativeExpressions(expressions, [&](const auto& leaves) {
                return hole(leaves, paths).template get<std::string>();
            });
            if (shared) {
                for (size_t i = 0; i < paths.size(); ++i)
                    locations[i][paths[i]] = {output, false};
                return *shared;
            }
        }
        return hole(values, paths);
    }
};
class Optimizer {
    Context& context;
    Module& module;
    const std::set<std::string>& owned;
    std::set<std::string> reserved;
    std::map<std::string, Json> bases;
    std::set<std::pair<std::string, size_t>> mappingIndex;
    std::vector<size_t> mappingsUnder(const std::string& path) const {
        std::vector<size_t> result;
        for (auto it = mappingIndex.lower_bound({path, 0}); it != mappingIndex.end() && it->first == path;
             ++it)
            result.push_back(it->second);
        const auto prefix = path + "/";
        for (auto it = mappingIndex.lower_bound({prefix, 0});
             it != mappingIndex.end() && it->first.starts_with(prefix); ++it)
            result.push_back(it->second);
        return result;
    }
    void updateMapping(size_t index, std::string pointer) {
        auto& mapping = context.result.mappings[index];
        mappingIndex.erase({mapping.pointer, index});
        mapping.pointer = std::move(pointer);
        mappingIndex.emplace(mapping.pointer, index);
    }
    struct TreeInfo {
        bool protectedValue = false, controls = false;
        std::optional<bool> eligible;
        std::optional<std::string> signature;
    };
    std::map<std::string, TreeInfo> trees;
    TreeInfo& treeInfo(const std::string& path, const Json& value) {
        if (const auto found = trees.find(path); found != trees.end())
            return found->second;
        TreeInfo info;
        if (value.is_object()) {
            info.protectedValue = value.contains("modifications");
            info.controls = value.contains("controls") && value["controls"].is_array();
            if (const auto bindings = value.find("bindings"); bindings != value.end())
                for (const auto& binding : *bindings)
                    if (binding.is_object() && binding.value("target_property_name", Json()) == "#jx_payload")
                        info.protectedValue = true;
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (!it.value().is_structured())
                    continue;
                const auto& child = treeInfo(path + "/" + pointerKey(it.key()), it.value());
                info.protectedValue |= child.protectedValue;
                info.controls |= child.controls;
            }
        } else if (value.is_array()) {
            for (size_t i = 0; i < value.size(); ++i) {
                if (!value[i].is_structured())
                    continue;
                const auto& child = treeInfo(path + "/" + std::to_string(i), value[i]);
                info.protectedValue |= child.protectedValue;
                info.controls |= child.controls;
            }
        }
        return trees.emplace(path, std::move(info)).first->second;
    }
    void invalidateTree(const std::string& path) {
        const auto prefix = path + "/";
        auto it = trees.lower_bound(prefix);
        while (it != trees.end() && it->first.starts_with(prefix))
            it = trees.erase(it);
        for (auto ancestor = path;;) {
            trees.erase(ancestor);
            if (ancestor.empty())
                break;
            const auto slash = ancestor.rfind('/');
            ancestor = slash == std::string::npos ? "" : ancestor.substr(0, slash);
        }
    }
    size_t sequence = 0, instances = 0, inlined = 0, derived = 0;
    std::string qualify(const std::string& name) const {
        const auto space = module.document.value("namespace", "");
        return space.empty() ? name : space + "." + name;
    }
    bool eligible(const std::string& path, const std::string& key, const Json& body) {
        if (!body.is_object() || body.contains("variables") || body.contains("anim_type") ||
            key.starts_with('$') || key.starts_with("__jx_"))
            return false;
        auto& info = treeInfo(path, body);
        if (!info.eligible)
            info.eligible = !info.protectedValue && body.dump().size() >= 300;
        if (context.incremental && !info.protectedValue) {
            if (!*info.eligible)
                context.smallTrees[path] = std::max(context.smallTrees[path], body.dump().size());
        }
        return *info.eligible;
    }
    void reserve(const Json& value) {
        if (value.is_object())
            for (auto it = value.begin(); it != value.end(); ++it) {
                reserved.insert(it.key());
                reserved.insert(it.key().substr(0, it.key().find('@')));
                reserve(it.value());
            }
        else if (value.is_array())
            for (const auto& child : value)
                reserve(child);
        else if (value.is_string())
            rewriteNativeTokens(value.get<std::string>(), [&](const std::string& token) {
                reserved.insert(token);
                return token;
            });
    }
    void factor(std::vector<Candidate> candidates) {
        ProfileScope profile(context.options, "Unify candidate trees");
        if (candidates.size() < 2)
            return;
        // Only a cohort with alternatives makes literal values/costs global
        // dependencies. A lone shape does not participate in sharing decisions.
        if (context.incremental)
            for (const auto& candidate : candidates)
                context.observedTrees.insert(candidate.path);
        std::string name;
        do {
            name = "__jx_tree_" + std::to_string(sequence++);
        } while (reserved.contains(name) || reserved.contains("$" + name));
        Unifier unifier("$" + name, candidates.size(), reserved);
        std::vector<const Json*> values;
        values.reserve(candidates.size());
        std::vector<std::string> paths(candidates.size());
        for (const auto& candidate : candidates)
            values.push_back(&candidate.body);
        auto common = unifier.build(values, paths);
        if (!unifier.valid)
            return;
        profile.step("Derive parameters and preserve literals");
        const auto derivedHere = unifier.deriveOffsets(common);
        common.update(unifier.defaults);
        // A derived definition initializes its parameters before inherited locals
        // exist. Carry compiler-owned literals into that same construction scope;
        // their canonical names sort before the expression parameters.
        for (size_t i = 0; i < unifier.overrides.size(); ++i) {
            auto& arguments = unifier.overrides[i];
            std::map<std::string, Json> literals;
            std::function<void(const Json&)> collect = [&](const Json& value) {
                if (value.is_object())
                    for (const auto& [key, child] : value.items()) {
                        if (key.starts_with("$__jx_0_literal_"))
                            literals[key] = child;
                        collect(child);
                    }
                else if (value.is_array())
                    for (const auto& child : value)
                        collect(child);
            };
            collect(candidates[i].body);
            std::vector<std::string> dependencies;
            for (const auto& value : arguments)
                if (value.is_string())
                    rewriteNativeTokens(value.get<std::string>(), [&](const std::string& token) {
                        if (literals.contains(token))
                            dependencies.push_back(token);
                        return token;
                    });
            for (const auto& token : dependencies) {
                const auto& literal = literals.at(token);
                if (literal.is_string() && (literal.get_ref<const std::string&>().starts_with('$') ||
                                            literal.get_ref<const std::string&>().starts_with('(')))
                    return; // Do not relocate a construction-time alias/expression.
                arguments[token] = literals.at(token);
                if (!common.contains(token) && !common.contains(token + "|default"))
                    common[token + "|default"] = literal;
            }
        }
        profile.step("Measure factoring benefit");
        const auto inherited = inheritance(candidates.front().key);
        const auto baseKey = name + (inherited.empty() ? "" : "@" + inherited);
        size_t oldBytes = 0, newBytes = baseKey.size() + common.dump().size();
        std::vector<std::string> keys;
        for (size_t i = 0; i < candidates.size(); ++i) {
            oldBytes += candidates[i].key.size() +
                        module.document[Json::json_pointer(candidates[i].path)].dump().size();
            keys.push_back(candidates[i].key.substr(0, candidates[i].key.find('@')) + "@" + qualify(name));
            newBytes += keys.back().size() + unifier.overrides[i].dump().size();
        }
        if (oldBytes <= newBytes + 128)
            return;
        profile.step("Rewrite factored instances");
        derived += derivedHere;
        for (const auto& [signature, parameter] : unifier.parameters)
            if (unifier.defaults.contains(parameter + "|default"))
                module.privateVariables.insert(parameter);
        bases[baseKey] = common;
        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto& candidate = candidates[i];
            const auto parentAt = candidate.path.rfind('/');
            const auto parentPath = candidate.path.substr(0, parentAt);
            auto& parent = module.document[Json::json_pointer(parentPath)];
            parent.erase(candidate.key);
            parent[keys[i]] = unifier.overrides[i];
            const auto variantPath = parentPath + "/" + pointerKey(keys[i]);
            invalidateTree(candidate.path);
            invalidateTree(variantPath);
            for (const auto mappingId : mappingsUnder(candidate.path)) {
                const auto& mapping = context.result.mappings[mappingId];
                const auto relative = mapping.pointer.substr(candidate.path.size());
                if (relative.empty()) {
                    updateMapping(mappingId, variantPath);
                    continue;
                }
                auto normalized = candidate.normalizedPaths.find(relative);
                if (normalized == candidate.normalizedPaths.end())
                    continue;
                const auto& target = normalized->second;
                std::string prefix;
                Location location{"", false};
                for (auto ancestor = target;;) {
                    if (const auto found = unifier.locations[i].find(ancestor);
                        found != unifier.locations[i].end()) {
                        prefix = ancestor;
                        location = found->second;
                        break;
                    }
                    if (ancestor.empty())
                        break;
                    const auto slash = ancestor.rfind('/');
                    ancestor = slash == std::string::npos ? "" : ancestor.substr(0, slash);
                }
                updateMapping(mappingId, (location.parameter ? variantPath : "/" + pointerKey(baseKey)) +
                                             location.path +
                                             (location.parameter ? "" : target.substr(prefix.size())));
            }
        }
        instances += candidates.size();
    }
    void factorReaders(const std::vector<PayloadTransportGroup>& groups) {
        // Run last: ancestors remain protected while the ordinary tree pass runs.
        // Only compiler-proven pack-group readers participate. Exact bodies,
        // excluding collection_index, preserve channel contracts and arithmetic.
        std::map<std::string, std::vector<Candidate>> cohorts;
        for (const auto& group : groups) {
            const auto pointer = Json::json_pointer(group.groupPath);
            if (!module.document.contains(pointer))
                continue;
            const auto& body = module.document[pointer];
            if (!body.contains("controls") || !body["controls"].is_array())
                continue;
            for (size_t i = 0; i < body["controls"].size(); ++i) {
                const auto& entry = body["controls"][i];
                if (!entry.is_object() || entry.size() != 1)
                    continue;
                const auto& key = entry.begin().key();
                const auto& reader = entry.begin().value();
                if (!key.starts_with("__jx_" + group.name + "_slot_") ||
                    !reader.contains("collection_index") || !reader["collection_index"].is_number_integer() ||
                    reader.contains("variables") || reader.contains("modifications"))
                    continue;
                auto signature = reader;
                signature.erase("collection_index");
                const auto path = group.groupPath + "/controls/" + std::to_string(i) + "/" + pointerKey(key);
                cohorts[signature.dump()].push_back(normalize(reader, path, key, {}, reserved));
            }
        }
        for (auto& [signature, cohort] : cohorts)
            factor(std::move(cohort));
    }
    void groups(const std::vector<std::pair<std::string, std::string>>& entries, bool families) {
        std::map<std::string, std::vector<Candidate>> cohorts;
        for (const auto& [path, key] : entries) {
            const auto& body = module.document[Json::json_pointer(path)];
            if (!eligible(path, key, body))
                continue;
            auto candidate = normalize(body, path, key, owned, reserved);
            const auto family = families ? module.templateSpecializations.at(key) : "";
            auto& info = treeInfo(path, body);
            if (!info.signature) {
                info.signature.emplace();
                appendShape(*info.signature, candidate.body);
            }
            const auto signature =
                "[" + Json(family).dump() + "," + Json(inheritance(key)).dump() + "," + *info.signature + "]";
            cohorts[signature].push_back(std::move(candidate));
        }
        for (auto& [key, cohort] : cohorts)
            factor(std::move(cohort));
    }
    void visit(const std::string& path) {
        const auto& copy = module.document[Json::json_pointer(path)];
        if (!copy.is_structured() || !treeInfo(path, copy).controls)
            return;
        if (copy.is_array()) {
            const auto size = copy.size();
            for (size_t i = 0; i < size; ++i)
                visit(path + "/" + std::to_string(i));
        } else if (copy.is_object()) {
            if (copy.contains("controls") && copy["controls"].is_array()) {
                const auto arrayPath = path + "/controls";
                std::vector<std::pair<std::string, std::string>> entries;
                for (size_t i = 0; i < copy["controls"].size(); ++i) {
                    const auto& entry = copy["controls"][i];
                    if (entry.is_object() && entry.size() == 1)
                        entries.emplace_back(arrayPath + "/" + std::to_string(i) + "/" +
                                                 pointerKey(entry.begin().key()),
                                             entry.begin().key());
                }
                groups(entries, false);
            }
            // Descend only the current tree, whose factored children are now thin.
            // Recursion can replace children: snapshot keys, not entire JSON subtrees.
            std::vector<std::string> children;
            const auto& current = module.document[Json::json_pointer(path)];
            for (auto it = current.begin(); it != current.end(); ++it)
                if (!it.key().starts_with('$') && it.key() != "variables")
                    children.push_back(it.key());
            for (const auto& key : children)
                visit(path + "/" + pointerKey(key));
        }
    }
    void inlineTemplates() {
        // Single-use internal specializations with an empty instantiation have
        // no override merge to interpret. Move their body into that exact scope
        // before anti-unification, so nested templates can share the whole tree.
        struct References {
            std::set<std::pair<std::string, std::string>> uses;
            size_t escaped = 0;
        };
        std::map<std::string, References> references;
        std::map<std::string, std::vector<std::string>> aliases;
        std::vector<std::pair<std::string, std::string>> names;
        for (const auto& [key, family] : module.templateSpecializations) {
            const auto bare = key.substr(0, key.find('@'));
            names.emplace_back(key, bare);
            aliases[bare].push_back(key);
            if (qualify(bare) != bare)
                aliases[qualify(bare)].push_back(key);
        }
        std::unordered_map<std::string, std::vector<std::string>> stringReferences;
        std::function<void(const Json&, const std::string&, bool, bool)> index;
        auto entry = [&](const std::string& name, const Json& child, const std::string& path, bool control,
                         bool add) {
            if (const auto found = aliases.find(inheritance(name)); found != aliases.end())
                for (const auto& key : found->second) {
                    auto& ref = references[key];
                    if (control && child.is_object() && child.empty()) {
                        if (add)
                            ref.uses.emplace(path, name);
                        else
                            ref.uses.erase({path, name});
                    } else if (add)
                        ++ref.escaped;
                    else
                        --ref.escaped;
                }
            index(child, path + "/" + pointerKey(name), false, add);
        };
        index = [&](const Json& value, const std::string& path, bool control, bool add) {
            if (value.is_object()) {
                for (const auto& [name, child] : value.items())
                    entry(name, child, path, control, add);
            } else if (value.is_array()) {
                for (size_t i = 0; i < value.size(); ++i)
                    index(value[i], path + "/" + std::to_string(i), path.ends_with("/controls"), add);
            } else if (value.is_string()) {
                const auto& text = value.get_ref<const std::string&>();
                auto [found, inserted] = stringReferences.try_emplace(text);
                if (inserted)
                    for (const auto& [key, bare] : names)
                        if (text.find(bare) != std::string::npos)
                            found->second.push_back(key);
                for (const auto& key : found->second) {
                    if (add)
                        ++references[key].escaped;
                    else
                        --references[key].escaped;
                }
            }
        };
        index(module.document, "", false, true);
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& [key, family] : module.templateSpecializations) {
                if (!module.document.contains(key))
                    continue;
                const auto& ref = references[key];
                if (ref.escaped || ref.uses.size() != 1 ||
                    ref.uses.begin()->first.starts_with("/" + pointerKey(key) + "/"))
                    continue;
                const auto body = module.document[key];
                if (protectedTree(body) || body.contains("variables") || body.contains("ignored"))
                    continue;
                const auto [parentPath, oldKey] = *ref.uses.begin();
                auto name = oldKey.substr(0, oldKey.find('@'));
                if (!inheritance(key).empty())
                    name += "@" + inheritance(key);
                const auto from = "/" + pointerKey(key);
                const auto oldPath = parentPath + "/" + pointerKey(oldKey);
                const auto to = parentPath + "/" + pointerKey(name);
                auto& parent = module.document[Json::json_pointer(parentPath)];
                // Update only the moved definition and replaced instantiation.
                entry(key, body, "", false, false);
                entry(oldKey, parent[oldKey], parentPath, true, false);
                parent.erase(oldKey);
                parent[name] = body;
                entry(name, parent[name], parentPath, true, true);
                for (auto& mapping : context.result.mappings) {
                    if (mapping.pointer == from || mapping.pointer.starts_with(from + "/"))
                        mapping.pointer = to + mapping.pointer.substr(from.size());
                    else if (mapping.pointer == oldPath || mapping.pointer.starts_with(oldPath + "/"))
                        mapping.pointer = to + mapping.pointer.substr(oldPath.size());
                }
                module.document.erase(key);
                changed = true;
                ++inlined;
            }
        }
    }

public:
    Optimizer(Context& context, Module& module, const std::set<std::string>& owned)
        : context(context), module(module), owned(owned) {
        reserve(module.document);
    }
    void run(const std::vector<PayloadTransportGroup>& readerGroups) {
        ProfileScope profile(context.options, "Measure input");
        const auto before = module.document.dump().size();
        profile.step("Inline templates");
        inlineTemplates();
        for (size_t i = 0; i < context.result.mappings.size(); ++i)
            mappingIndex.emplace(context.result.mappings[i].pointer, i);
        profile.step("Factor template families");
        std::vector<std::pair<std::string, std::string>> templates;
        for (const auto& [key, family] : module.templateSpecializations)
            if (module.document.contains(key))
                templates.emplace_back("/" + pointerKey(key), key);
        groups(templates, true);
        profile.step("Factor control subtrees");
        std::vector<std::string> roots;
        for (auto it = module.document.begin(); it != module.document.end(); ++it)
            if (it.value().is_object())
                roots.push_back("/" + pointerKey(it.key()));
        for (const auto& root : roots)
            visit(root);
        profile.step("Factor payload readers");
        factorReaders(readerGroups);
        profile.step("Emit bases and collect statistics");
        for (const auto& [key, body] : bases)
            module.document[key] = body;
        const auto after = module.document.dump().size();
        context.result.optimizationStatistics["control_trees"] = {
            {"shared_bases", bases.size()},
            {"factored_instances", instances},
            {"inlined_specializations", inlined},
            {"derived_parameters", derived},
            {"saved_bytes", before > after ? before - after : 0}};
    }
};
} // namespace
void deduplicateControlTrees(Context& context, Module& module, const std::set<std::string>& ownedNames,
                             const std::vector<PayloadTransportGroup>& groups) {
    Optimizer(context, module, ownedNames).run(groups);
}
} // namespace jsonuic::detail
