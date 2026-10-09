#include "Internal.hpp"
#include <sstream>

namespace bedrock::jsonui::detail {
std::string controlPath(const std::string& pointer) {
    std::istringstream stream(pointer);
    std::string part, result;
    bool skipIndex = false;
    while (std::getline(stream, part, '/')) {
        if (part.empty())
            continue;
        if (skipIndex) {
            skipIndex = false;
            continue;
        }
        if (part == "controls") {
            skipIndex = true;
            continue;
        }
        std::string decoded;
        for (size_t i = 0; i < part.size(); ++i) {
            if (part[i] == '~' && i + 1 < part.size() && (part[i + 1] == '0' || part[i + 1] == '1')) {
                decoded += part[++i] == '0' ? '~' : '/';
            } else
                decoded += part[i];
        }
        if (auto inheritance = decoded.find('@'); inheritance != std::string::npos)
            decoded.resize(inheritance);
        if (!result.empty())
            result += '/';
        result += decoded;
    }
    return result;
}
void fingerprint(Json& layout) {
    // Stable compatibility fingerprint, not a security/integrity hash.
    layout.erase("layout_hash");
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char byte : layout.dump()) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    const char* digits = "0123456789abcdef";
    std::string value(16, '0');
    for (size_t i = 0; i < 16; ++i)
        value[15 - i] = digits[(hash >> (4 * i)) & 15];
    layout["layout_hash"] = "fnv1a64:" + value;
}
void emitLayouts(Context& context, const Module& module) {
    std::set<std::string> destinations;
    for (const auto& emission : module.emissions) {
        if (!destinations.insert(emission.destination).second)
            throw Failure("Duplicate layout destination '" + emission.destination + "'", emission.source);
        Json layout = {{"schema_version", context.result.layout.at("schema_version")},
                       {"payload", context.result.layout.at("payload")},
                       {"constants", context.result.layout.at("constants")},
                       {"structures", Json::object()},
                       {"instances", Json::object()}};
        for (const auto& selection : emission.selections) {
            std::vector<std::string> matches;
            // Select one instance or a static control subtree. A suffix must
            // identify one subtree, even when it contains many structure instances.
            std::set<std::string> roots;
            for (const auto& [path, source] : context.instanceSources) {
                if (path == selection.control || path.starts_with(selection.control + "/"))
                    roots.insert(selection.control);
            }
            if (roots.empty()) {
                for (const auto& [path, source] : context.instanceSources) {
                    auto needle = "/" + selection.control;
                    size_t at = 0;
                    while ((at = path.find(needle, at)) != std::string::npos) {
                        auto end = at + needle.size();
                        if (end == path.size() || path[end] == '/')
                            roots.insert(path.substr(0, end));
                        ++at;
                    }
                }
            }
            if (roots.empty())
                throw Failure("No generated structure instance matches '" + selection.control + "'",
                              selection.source);
            if (roots.size() > 1)
                throw Failure("Ambiguous instance '" + selection.control + "'; use its full control path",
                              selection.source);
            for (const auto& [path, source] : context.instanceSources) {
                if (path != *roots.begin() && !path.starts_with(*roots.begin() + "/")) continue;
                const auto& instance = context.result.layout.at("instances").at(path);
                layout["instances"][path] = instance;
                const std::string structure = instance.at("structure");
                layout["structures"][structure] = context.result.layout.at("structures").at(structure);
                context.result.references.push_back({selection.source, source});
            }
        }
        // A packed slot may contain members outside the selected subtree: emit
        // the complete group contract so script writers cannot erase neighbours.
        if (context.result.layout.contains("pack_groups")) {
            std::set<std::string> selectedGroups;
            for (const auto& instance : layout["instances"])
                if (instance.contains("pack_group")) selectedGroups.insert(instance["pack_group"].get<std::string>());
            for (const auto& name : selectedGroups) {
                const auto& group = context.result.layout["pack_groups"][name];
                layout["pack_groups"][name] = group;
                for (const auto& member : group["members"]) {
                    const auto key = member.get<std::string>();
                    const auto& instance = context.result.layout["instances"][key];
                    layout["instances"][key] = instance;
                    const auto type = instance["structure"].get<std::string>();
                    layout["structures"][type] = context.result.layout["structures"][type];
                }
            }
        }
        if (context.result.layout.contains("aliases")) {
            for (const auto& [alias, path] : context.result.layout["aliases"].items()) {
                const auto key = path.get<std::string>();
                if (layout["instances"].contains(key) ||
                    (layout.contains("pack_groups") && layout["pack_groups"].contains(key)))
                    layout["aliases"][alias] = path;
            }
        }
        fingerprint(layout);
        context.result.artifacts.push_back({emission.destination, std::move(layout), emission.source});
    }
}
} // namespace bedrock::jsonui::detail
