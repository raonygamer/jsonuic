#include "BindingOptimization.hpp"
#include <algorithm>

namespace bedrock::jsonui::detail {
namespace {
Json relay(const std::string& source, const std::string& property) {
    return {{"binding_type", "view"},
            {"source_control_name", source},
            {"source_property_name", property},
            {"target_property_name", property}};
}
} // namespace
void optimizePayloadTransport(Context& context, Module& module,
                              const std::vector<PayloadTransportGroup>& groups) {
    const auto before = module.document.dump().size();
    size_t slots = 0, fields = 0, removed = 0, sequence = 0;
    std::set<std::string> reserved;
    std::function<void(const Json&)> reserve = [&](const Json& value) {
        if (value.is_object())
            for (const auto& [key, child] : value.items()) {
                reserved.insert(key);
                reserve(child);
            }
        else if (value.is_array())
            for (const auto& child : value)
                reserve(child);
        else if (value.is_string())
            rewriteNativeTokens(value.get<std::string>(), [&](const auto& token) {
                reserved.insert(token);
                return token;
            });
    };
    reserve(module.document);
    const auto fresh = [&](const std::string& prefix) {
        std::string name;
        do {
            name = prefix + std::to_string(sequence++);
        } while (reserved.contains(name));
        reserved.insert(name);
        return name;
    };
    for (const auto& info : groups) {
        auto& group = module.document[Json::json_pointer(info.groupPath)];
        auto& owner = module.document[Json::json_pointer(info.ownerPath)];
        if (!group.contains("bindings") || !owner.contains("bindings"))
            continue;
        std::map<std::string, std::string> readers;
        for (size_t i = 0; i < group["controls"].size(); ++i) {
            const auto& entry = group["controls"][i];
            readers[entry.begin().key()] =
                info.groupPath + "/controls/" + std::to_string(i) + "/" + pointerKey(entry.begin().key());
        }
        struct Field {
            size_t ownerIndex, readerIndex;
            std::string path, target;
            Json decode;
        };
        std::vector<Field> moving;
        std::map<std::string, std::string> payloads;
        std::set<std::string> removedProperties;
        std::set<size_t> ownerRelays;
        bool valid = true;
        for (const auto& binding : group["bindings"]) {
            const auto reader = binding.value("source_control_name", "");
            if (!readers.contains(reader) || binding.value("binding_type", "") != "view") {
                valid = false;
                break;
            }
            const auto& body = module.document[Json::json_pointer(readers.at(reader))];
            size_t decoder = body["bindings"].size(), upstream = owner["bindings"].size();
            const auto raw = binding.value("source_property_name", "");
            const auto target = binding.value("target_property_name", "");
            removedProperties.insert(raw);
            removedProperties.insert(target);
            for (size_t i = 0; i < body["bindings"].size(); ++i)
                if (body["bindings"][i].value("target_property_name", "") == raw)
                    decoder = i;
            for (size_t i = 0; i < owner["bindings"].size(); ++i)
                if (const auto& candidate = owner["bindings"][i];
                    candidate.size() == 4 && candidate.value("binding_type", "") == "view" &&
                    candidate.value("source_control_name", "") == info.name &&
                    candidate.value("source_property_name", "") == target &&
                    candidate.value("target_property_name", "") == target)
                    upstream = i;
            if (decoder == body["bindings"].size() || upstream == owner["bindings"].size()) {
                valid = false;
                break;
            }
            const auto& decode = body["bindings"][decoder];
            if (decode.contains("source_control_name") || decode.value("binding_type", "") != "view") {
                valid = false;
                break;
            }
            if (!payloads.contains(reader))
                payloads[reader] = fresh("#jx_transport_payload_");
            moving.push_back({upstream, decoder, readers.at(reader), target, decode});
            ownerRelays.insert(upstream);
        }
        // Preserve authored consumers of intermediate group/reader properties.
        std::function<void(const Json&, const std::string&)> consumers;
        consumers = [&](const Json& value, const std::string& path) {
            if (value.is_object()) {
                if (value.contains("bindings") && !value["bindings"].is_array()) {
                    valid = false; // An opaque binding array can contain intermediate consumers.
                    return;
                }
                for (const auto& binding : value.value("bindings", Json::array())) {
                    if (!binding.is_object()) {
                        valid = false;
                        continue;
                    }
                    const auto source = binding.value("source_control_name", "");
                    if ((source == info.name && path != info.ownerPath) ||
                        (readers.contains(source) && path != info.groupPath))
                        valid = false;
                    if (source.starts_with('$') || source.starts_with('(')) {
                        const auto property = binding.value("source_property_name", "");
                        rewriteNativeTokens(property, [&](const auto& token) {
                            if (token.starts_with('$') || removedProperties.contains(token))
                                valid = false;
                            return token;
                        });
                    }
                }
                for (const auto& [key, child] : value.items())
                    consumers(child, path + "/" + pointerKey(key));
            } else if (value.is_array())
                for (size_t i = 0; i < value.size(); ++i)
                    consumers(value[i], path + "/" + std::to_string(i));
        };
        consumers(module.document, "");
        for (size_t i = 0; i < owner["bindings"].size(); ++i)
            if (owner["bindings"][i].value("source_control_name", "") == info.name &&
                !ownerRelays.contains(i))
                valid = false;
        if (!valid || moving.size() <= payloads.size())
            continue;
        const auto minimum = fresh("#jx_transport_int_min_");
        Json groupBindings = Json::array(), ownerBindings = Json::array();
        for (const auto& [reader, payload] : payloads) {
            auto binding = relay(reader, payload);
            binding["source_property_name"] = "#jx_payload";
            groupBindings.push_back(binding);
            ownerBindings.push_back(relay(info.name, payload));
            owner["property_bag"][payload] = 0;
        }
        std::map<std::string, std::map<size_t, size_t>> indices;
        bool needsMinimum = false;
        for (const auto& field : moving) {
            const auto reader = field.path.substr(field.path.rfind('/') + 1);
            auto decode = field.decode;
            decode["source_property_name"] =
                rewriteNativeTokens(decode["source_property_name"], [&](const auto& token) {
                    if (token == "#jx_payload")
                        return payloads.at(reader);
                    if (token == "#jx_int_min") {
                        needsMinimum = true;
                        return minimum;
                    }
                    return token;
                });
            decode["target_property_name"] = field.target;
            indices[field.path][field.readerIndex] = ownerBindings.size();
            ownerBindings.push_back(decode);
        }
        if (needsMinimum)
            owner["property_bag"][minimum] = -2147483648LL;
        std::map<size_t, size_t> ownerIndices;
        for (size_t i = 0; i < owner["bindings"].size(); ++i)
            if (!ownerRelays.contains(i)) {
                ownerIndices[i] = ownerBindings.size();
                ownerBindings.push_back(owner["bindings"][i]);
            }
        for (auto& mapping : context.result.mappings) {
            const auto ownerPrefix = info.ownerPath + "/bindings/";
            const auto groupPrefix = info.groupPath + "/bindings/";
            if (mapping.pointer.starts_with(groupPrefix)) {
                const auto suffix = mapping.pointer.substr(groupPrefix.size());
                const auto i = std::stoul(suffix);
                if (i < moving.size()) {
                    const auto& field = moving[i];
                    mapping.pointer = ownerPrefix + std::to_string(indices[field.path][field.readerIndex]);
                }
                continue;
            }
            if (mapping.pointer.starts_with(ownerPrefix)) {
                const auto suffix = mapping.pointer.substr(ownerPrefix.size());
                const auto i = std::stoul(suffix);
                if (ownerIndices.contains(i))
                    mapping.pointer = ownerPrefix + std::to_string(ownerIndices.at(i)) +
                                      (suffix.find_first_not_of("0123456789") == std::string::npos
                                           ? ""
                                           : suffix.substr(suffix.find_first_not_of("0123456789")));
                else {
                    for (const auto& field : moving)
                        if (field.ownerIndex == i)
                            mapping.pointer =
                                ownerPrefix + std::to_string(indices[field.path][field.readerIndex]);
                }
            }
        }
        for (const auto& [path, moved] : indices) {
            auto& reader = module.document[Json::json_pointer(path)];
            Json bindings = Json::array();
            const auto prefix = path + "/bindings/";
            for (size_t i = 0; i < reader["bindings"].size(); ++i) {
                for (auto& mapping : context.result.mappings)
                    if (mapping.pointer == prefix + std::to_string(i) ||
                        mapping.pointer.starts_with(prefix + std::to_string(i) + "/")) {
                        const auto suffix = mapping.pointer.substr((prefix + std::to_string(i)).size());
                        mapping.pointer =
                            moved.contains(i)
                                ? info.ownerPath + "/bindings/" + std::to_string(moved.at(i)) + suffix
                                : prefix + std::to_string(bindings.size()) + suffix;
                    }
                if (!moved.contains(i))
                    bindings.push_back(reader["bindings"][i]);
            }
            reader["bindings"] = std::move(bindings);
        }
        owner["bindings"] = std::move(ownerBindings);
        group["bindings"] = std::move(groupBindings);
        slots += payloads.size();
        fields += moving.size();
        removed += 2 * (moving.size() - payloads.size());
    }
    const auto after = module.document.dump().size();
    context.result.optimizationStatistics["payload_transport"] = {
        {"relayed_slots", slots},
        {"moved_decoders", fields},
        {"removed_bindings", removed},
        {"saved_bytes", before > after ? before - after : 0}};
}
} // namespace bedrock::jsonui::detail
