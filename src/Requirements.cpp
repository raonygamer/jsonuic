#include "Condition.hpp"

namespace jsonuic::detail {
namespace {
bool sameSpan(const SourceSpan& a, const SourceSpan& b) {
    return a.file == b.file && a.begin == b.begin && a.end == b.end;
}
// A control's own children that declare instances: !use entries and pack group members.
bool declares(const Json& body, const SourceSpan& structure, const Module& module) {
    if (!body.is_object() || !body.contains("controls") || !body["controls"].is_array())
        return false;
    const auto uses = [&](const Json& node) {
        if (!node.is_object() || node.value("__jx", "") != "use")
            return false;
        const auto type = node.value("type", "");
        return module.structures.contains(type) && sameSpan(module.structures.at(type).source, structure);
    };
    for (const auto& child : body["controls"]) {
        if (uses(child))
            return true;
        if (child.is_object() && child.value("__jx", "") == "packgroup")
            for (const auto& member : child.value("members", Json::array()))
                if (uses(member))
                    return true;
    }
    return false;
}
class Checker {
public:
    Checker(Module& module) : module(module), space(module.document.value("namespace", "")) {
        for (const auto& [key, family] : module.templateSpecializations) {
            templated.insert(key.substr(0, key.find('@')));
            families[key.substr(0, key.find('@'))] = family;
        }
        for (const auto& [name, signature] : module.templates)
            templated.insert(name);
    }
    void run() {
        // Requirements a definition cannot settle become requirements of that
        // definition, checked again at its own sites (fixpoint, deduplicated).
        for (size_t iteration = 0; iteration < 256; ++iteration) {
            changed = false;
            for (auto it = module.document.begin(); it != module.document.end(); ++it)
                if (it.value().is_object())
                    site(it.key(), it.value(), "/" + pointerKey(it.key()), it.key().substr(0, it.key().find('@')),
                         {});
            if (!changed) {
                for (auto& [name, signature] : module.templates)
                    if (module.requirements.contains(name))
                        signature.requirements = module.requirements.at(name);
                return;
            }
        }
        throw Failure("Requirement propagation does not converge", {});
    }

private:
    Module& module;
    std::string space;
    bool changed = false;
    std::set<std::string> templated; // Definitions generated from templates.
    std::map<std::string, std::string> families;
    std::string authored(const std::string& name) const {
        return families.contains(name) ? families.at(name) : name;
    }
    // A definition's own and-only requirements hold inside its body.
    bool assumed(const std::string& definition, const SourceSpan& structure) const {
        const auto found = module.requirements.find(definition);
        if (found == module.requirements.end())
            return false;
        for (const auto& requirement : found->second) {
            const auto& pieces = requirement.at("condition");
            bool conjunction = true;
            for (size_t i = 0; i < pieces.size(); ++i)
                conjunction &= i % 2 ? pieces[i] == "and" : pieces[i].is_object();
            if (conjunction)
                for (size_t i = 0; i < pieces.size(); i += 2)
                    if (sameSpan(getSpan(pieces[i].at("structure_source")), structure))
                        return true;
        }
        return false;
    }
    std::string target(const std::string& key) const {
        const auto at = key.find('@');
        if (at == std::string::npos)
            return {};
        auto base = key.substr(at + 1);
        const auto dot = base.find('.');
        if (dot != std::string::npos && base.substr(0, dot) == space)
            return base.substr(dot + 1);
        return base;
    }
    void site(const std::string& key, const Json& body, const std::string& pointer, const std::string& definition,
              std::vector<const Json*> ancestors) {
        const auto name = target(key);
        if (!name.empty() && module.requirements.contains(name)) {
            const auto requirements = module.requirements.at(name); // May grow while checking.
            for (const auto& requirement : requirements)
                check(requirement, key, pointer, definition, ancestors, name);
        }
        if (!body.is_object() || !body.contains("controls") || !body["controls"].is_array())
            return;
        ancestors.push_back(&body);
        const auto& controls = body["controls"];
        for (size_t i = 0; i < controls.size(); ++i) {
            const auto& child = controls[i];
            if (!child.is_object() || child.contains("__jx"))
                continue;
            for (auto it = child.begin(); it != child.end(); ++it)
                site(it.key(), it.value(), pointer + "/controls/" + std::to_string(i) + "/" + pointerKey(it.key()),
                     definition, ancestors);
        }
    }
    void check(const Json& requirement, const std::string& key, const std::string& pointer,
               const std::string& definition, const std::vector<const Json*>& ancestors, const std::string& name) {
        const auto source = getSpan(requirement.at("source"));
        const auto& pieces = requirement.at("condition");
        std::set<size_t> satisfied;
        const auto proven = [&](const Json& piece) -> Condition::Value {
            if (piece.value("__jx", "") != "ancestor_uses")
                throw Failure("Unsupported predicate in !requires", source);
            const auto structure = getSpan(piece.at("structure_source"));
            for (const auto* ancestor : ancestors)
                if (declares(*ancestor, structure, module))
                    return 1;
            if (const auto found = module.instanceParameters.find(definition);
                found != module.instanceParameters.end())
                for (const auto& parameter : found->second)
                    if (sameSpan(parameter, structure))
                        return 1;
            if (assumed(definition, structure))
                return 1;
            return std::nullopt; // An instantiation of this definition may still provide it.
        };
        auto result = Condition(pieces, source, proven).evaluate();
        if (result && *result)
            return;
        const bool derived = pointer.find('/', 1) == std::string::npos;
        const bool deferrable = derived || templated.contains(definition);
        const bool open = !result;
        if (!result && !deferrable) {
            // Nothing above this definition is visible: an unproven ancestor is absent.
            result = Condition(pieces, source, [&](const Json& piece) -> Condition::Value {
                         return proven(piece).value_or(0);
                     }).evaluate();
            if (*result)
                return;
        }
        if (result || !deferrable) {
            const auto message = requirement.value("message", "");
            const auto site = module.declarations.contains(pointer) ? module.declarations.at(pointer) : source;
            throw Failure("Requirement of '" + authored(name) + "' not met by '" + key.substr(0, key.find('@')) + "': " +
                              (message.empty() ? "!requires(" + requirement.value("text", "") + ")" : message) +
                              (open ? "; add a matching !requires to '" + authored(definition) + "' to defer it" : ""),
                          site);
        }
        // Keep only what the outer site must still provide.
        auto residual = requirement;
        for (auto& piece : residual["condition"])
            if (piece.is_object() && proven(piece))
                piece = "1";
        auto& inherited = module.requirements[definition];
        if (inherited.is_null())
            inherited = Json::array();
        for (const auto& existing : inherited)
            if (existing == residual)
                return;
        inherited.push_back(std::move(residual));
        changed = true;
    }
};
} // namespace
void checkRequirements(Module& module) {
    Checker(module).run();
}
} // namespace jsonuic::detail
