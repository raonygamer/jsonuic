#include "BindingOptimization.hpp"
#include "Condition.hpp"
#include "Expression.hpp"
#include "Internal.hpp"
#include "NativeExpression.hpp"
#include "StaticMath.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

namespace jsonuic::detail {
void view(Json& control, const std::string& expression, const std::string& target,
          const std::string& source = {}, const NativeExpressionTypes& types = {}) {
    if (!control.contains("bindings"))
        control["bindings"] = Json::array();
    auto safe = nativeExpression(expression, types);
    if (target == "#visible" || target == "#enabled")
        safe = "(" + safe + " = true)";
    Json binding = {
        {"binding_type", "view"}, {"source_property_name", safe}, {"target_property_name", target}};
    if (!source.empty())
        binding["source_control_name"] = source;
    control["bindings"].push_back(binding);
}
struct Instance {
    Structure structure;
    std::string name;
    uint64_t start;
    SourceSpan source;
    std::string group, owner;
    std::string declaration; // Pointer of the control whose controls declare the !use.
};
class Lowerer {
public:
    Context& c;
    Module& module;
    std::map<std::string, Instance> instances;
    struct PacketOwner {
        std::string declaration, instance, structure;
    };
    std::vector<PacketOwner> packetOwners, rowOwners;
    struct StaticRow {
        bool record = false;
        bool text = false;
    };
    // Only constant subscripts actually referenced by the document need gates.
    struct StaticArray {
        std::string input;
        uint64_t at = 0, stride = 0;
        bool inVariant = false;
        std::map<uint64_t, StaticRow> slots;
    };
    std::map<std::string, std::map<std::string, StaticArray>> staticRows;
    std::map<std::string, std::map<std::string, std::string>> rowAliases, baseViews;
    std::map<std::string, std::map<std::string, std::string>> columnViews;
    // Indices used by this definition, after template expansion.
    std::map<std::string, std::set<uint64_t>> columnReads;
    std::set<std::string> channels; // Language 10: one packet !use per channel.
    std::map<std::string, Instance> groupedInstances;
    std::map<std::string, std::string> groupOwners;
    std::map<std::string, std::string> groupOwnerPointers;
    GeneratedBindingTargets generatedBindings;
    BindingSourceOwners bindingSourceOwners;
    std::set<std::string> ownedNames;
    NativeExpressionTypes rawExpressionTypes;
    std::vector<PayloadTransportGroup> payloadGroups;
    std::map<std::string, Json> parentRelays;
    std::map<std::string, uint64_t> next;
    std::set<std::pair<std::string, uint64_t>> allocated;
    std::string definition, currentPath;
    std::set<std::string> exportedInstances; // Passed to Instance<S> template parameters.
    std::map<std::string, std::vector<Instance>> allocatedInstances; // Every definition, for assertions.
    std::set<std::string> ambiguousInstances;
    size_t bindingId = 0;
    Lowerer(Context& context, Module& m) : c(context), module(m) {}
    int64_t allocation(const Json& value) {
        if (value.is_number_integer())
            return value.get<int64_t>();
        const std::string operation = value.at("operation");
        auto source = getSpan(value.at("source"));
        if (operation == "offset") {
            const std::string name = value.at("instance");
            if (ambiguousInstances.contains(name))
                throw Failure("Instance '" + name + "' is declared by several definitions; !offsetof is ambiguous",
                              source);
            if (!instances.contains(name))
                throw Failure("Instance '" + name + "' must be allocated before !offsetof is used", source);
            c.result.references.push_back({source, instances.at(name).source});
            return static_cast<int64_t>(instances.at(name).start);
        }
        const auto left = allocation(value.at("left")), right = allocation(value.at("right"));
        if (left < -1000000 || left > 1000000 || right < -1000000 || right > 1000000)
            throw Failure("Allocation expression operand exceeds supported slot range", source);
        if (operation == "/" && right == 0)
            throw Failure("Division by zero in allocation expression", source);
        if (operation == "+")
            return left + right;
        if (operation == "-")
            return left - right;
        if (operation == "*")
            return left * right;
        return left / right;
    }

    std::string exposed(const Instance& i, const Field& f, bool presence = false) const {
        return "#__jx_" + std::to_string(i.group.size()) + "_" + i.group + "_" +
               std::to_string(i.name.size()) + "_" + i.name + "_" + nativeMember(f.name) +
               (presence ? "_present" : "");
    }
    void addAlias(const std::string& alias, const std::string& path, const SourceSpan& source) {
        auto& aliases = c.result.layout["aliases"];
        if (aliases.is_null())
            aliases = Json::object();
        if (aliases.contains(alias))
            throw Failure("Duplicate layout alias '" + alias + "'", source);
        // A path has one canonical alias; never choose arbitrarily during migration.
        for (const auto& value : aliases)
            if (value == path)
                throw Failure("Control path has multiple layout aliases", source);
        aliases[alias] = path;
    }
    void collectGroups(Json& node, const std::string& path) {
        if (module.directives.contains(path) && node.is_object() && node.value("__jx", "") == "packgroup") {
            const auto span = getSpan(node["source"]);
            const std::string name = node["name"];
            const auto controlsAt = path.rfind("/controls/");
            if (controlsAt == std::string::npos || path.find('/', controlsAt + 10) != std::string::npos)
                throw Failure("Pack group must be a direct entry in a control's controls array", span);
            const auto parentPath = path.substr(0, controlsAt);
            const auto ownerPath = controlPath(parentPath);
            const auto owner = ownerPath.substr(ownerPath.find_last_of('/') + 1);
            if (groupOwners.contains(name))
                throw Failure("Duplicate pack group '" + name + "'", span);
            groupOwners[name] = ownerPath;
            groupOwnerPointers[name] = parentPath;
            Structure combined;
            combined.name = name;
            combined.source = span;
            std::vector<Instance> members;
            std::set<std::string> fieldNames;
            for (size_t k = 0; k < node["members"].size(); ++k) {
                const auto& member = node["members"][k];
                const auto memberPath = path + "/members/" + std::to_string(k);
                if (!module.directives.contains(memberPath) || !member.is_object() ||
                    member.value("__jx", "") != "use")
                    throw Failure("Pack group members must be !use instances (or !for expansions of !use)",
                                  span);
                auto memberSpan = getSpan(member["source"]);
                if (member.contains("start"))
                    throw Failure("Pack group owns allocation; remove member at(...) offsets", memberSpan);
                const std::string type = member["type"], instanceName = member["name"];
                if (!module.structures.contains(type))
                    throw Failure("Unknown structure '" + type + "'", memberSpan);
                if (module.structures.at(type).transport == "Binding")
                    throw Failure("Binding transport frames cannot join a pack group", memberSpan);
                if (groupedInstances.contains(instanceName) ||
                    std::any_of(members.begin(), members.end(),
                                [&](const auto& i) { return i.name == instanceName; }))
                    throw Failure("Duplicate pack group instance '" + instanceName + "'", memberSpan);
                Instance i{module.structures.at(type), instanceName, 0, memberSpan, name, owner};
                if (i.structure.fields.empty())
                    throw Failure("Pack group member structure has no fields", memberSpan);
                if (members.empty())
                    combined.collection = i.structure.collection;
                for (auto f : i.structure.fields) {
                    if (f.collection != combined.collection || f.scope != "collection")
                        throw Failure("Pack group members must use collection scope and the same collection",
                                      f.source);
                    f.name = instanceName + "__" + f.name;
                    f.transform = nullptr;
                    f.transformReferences.clear();
                    if (!fieldNames.insert(f.name).second)
                        throw Failure("Ambiguous generated field name", f.source);
                    combined.fields.push_back(f);
                }
                members.push_back(std::move(i));
            }
            const bool aggressive = node.value("aggressive", false);
            if (aggressive)
                packFree(combined);
            else {
                // First-fit in declaration order; keep ItemSlot allocation after data.
                combined.aggressive = true;
                pack(combined);
            }
            auto startValue = node.contains("start") ? allocation(node["start"])
                                                     : static_cast<int64_t>(next[combined.collection]);
            if (startValue < 0 || startValue + static_cast<int64_t>(combined.slots) > 1000000)
                throw Failure("Pack group allocation exceeds supported slot range", span);
            const auto start = static_cast<uint64_t>(startValue);
            for (uint64_t slot = start; slot < start + combined.slots; ++slot)
                if (!allocated.insert({combined.collection, slot}).second)
                    throw Failure("Pack group overlaps an allocated slot", span);
            next[combined.collection] = start + combined.slots;
            Instance packed{combined, name, start, span, {}, {}};
            const auto groupPath = path + "/" + pointerKey(name);
            const auto groupControlPath = controlPath(groupPath);
            payloadGroups.push_back({parentPath, groupPath, name});
            const std::string groupAlias = node.value("alias", "");
            if (!groupAlias.empty())
                addAlias(groupAlias, groupControlPath, span);
            Json generated = generate(packed, groupPath);
            auto& parent = parentRelays[parentPath];
            if (parent.is_null())
                parent = Json::object();
            size_t fieldIndex = 0;
            Json manifestMembers = Json::array();
            uint64_t dataSlots = 0;
            std::set<uint64_t> payloadSlots;
            for (auto& i : members) {
                i.start = start;
                Json fields = Json::object();
                for (auto& f : i.structure.fields) {
                    const auto& packedField = combined.fields[fieldIndex++];
                    f.slot = packedField.slot;
                    f.multiplier = packedField.multiplier;
                    fields[f.name] = {{"kind", f.kind},          {"collection_name", f.collection},
                                      {"index", start + f.slot}, {"slot_offset", f.slot},
                                      {"scope", f.scope},        {"condition", f.condition}};
                    if (f.kind == "radix") {
                        payloadSlots.insert(f.slot);
                        fields[f.name].update({{"min", f.min},
                                               {"max", f.max},
                                               {"radix", f.radix},
                                               {"multiplier", f.multiplier}});
                        if (f.enumInfo.is_object())
                            fields[f.name]["enum"] = f.enumInfo;
                        if (f.transform.is_array())
                            fields[f.name]["transform"] = f.transform;
                    }
                    const bool item = f.kind == "ItemSlot";
                    if (item)
                        continue;
                    const std::string property = exposed(i, f, item);
                    rawExpressionTypes[property] = NativeType::Integer;
                    module.privateProperties.insert(property);
                    view(generated, item ? "(not (#jx_item = -1))" : "#" + nativeMember(packedField.name),
                         property, readerName(packed, packedField));
                    view(parent, property, property, name);
                    parent["property_bag"][property] = item ? Json(false) : Json(f.min);
                }
                const auto instancePath = controlPath(groupPath) + "/" + i.name;
                const auto& member = node["members"][manifestMembers.size()];
                if (member.contains("alias") || !groupAlias.empty()) {
                    const std::string memberAlias = member.value("alias", i.name);
                    addAlias(groupAlias.empty() ? memberAlias : groupAlias + "/" + memberAlias, instancePath,
                             i.source);
                }
                c.instanceSources[instancePath] = i.source;
                c.result.layout["instances"][instancePath] = {{"structure", i.structure.name},
                                                              {"start_index", start},
                                                              {"pack_group", controlPath(groupPath)},
                                                              {"ordinal", manifestMembers.size()},
                                                              {"fields", fields}};
                manifestMembers.push_back(instancePath);
                c.result.symbols.push_back(
                    {i.name, "instance", i.structure.name + "; pack group " + name, i.source});
                c.result.references.push_back({i.source, i.structure.source});
                groupedInstances.emplace(i.name, i);
            }
            dataSlots = payloadSlots.size();
            c.result.layout["pack_groups"][controlPath(groupPath)] = {
                {"start_index", start},
                {"slot_count", combined.slots},
                {"data_slot_count", dataSlots},
                {"packing", aggressive ? "aggressive_free_order" : "opportunistic"},
                {"members", manifestMembers},
                {"owner", ownerPath}};
            c.result.symbols.push_back(
                {name, "packgroup",
                 std::to_string(combined.slots) +
                     (aggressive ? " slots; free-order packing" : " slots; opportunistic packing"),
                 span});
            node = {{name, std::move(generated)}};
            c.result.mappings.push_back({groupPath, span, name, {}});
            return;
        }
        if (node.is_object()) {
            // Parent bindings/property_bag may be appended while visiting a group.
            std::vector<std::string> keys;
            for (auto it = node.begin(); it != node.end(); ++it)
                keys.push_back(it.key());
            for (const auto& key : keys)
                collectGroups(node[key], path + "/" + pointerKey(key));
        } else if (node.is_array())
            for (size_t k = 0; k < node.size(); ++k)
                collectGroups(node[k], path + "/" + std::to_string(k));
    }
    void collect(Json& node, const std::string& path) {
        if (module.directives.contains(path) && node.is_object() && node.value("__jx", "") == "use") {
            const std::string type = node["type"], name = node["name"];
            auto span = getSpan(node["source"]);
            if (!module.structures.contains(type))
                throw Failure("Unknown structure '" + type + "'", span);
            if (instances.contains(name))
                throw Failure("Duplicate instance '" + name + "' in control definition", span);
            auto s = module.structures.at(type);
            if (s.transport == "Binding") {
                if (node.contains("start"))
                    throw Failure(s.packet ? "A packet has no slot allocation; remove at(...)"
                                           : "A Binding transport frame has no slot allocation; remove at(...)",
                                  span);
                if (s.packet) {
                    // A channel carries one packet: a second decoder would latch and slice the same text again.
                    if (!channels.insert(s.binding).second)
                        throw Failure("Channel " + s.binding + " already has a !use; a channel carries one packet",
                                      span);
                }
                Instance instance{s, name, 0, span, {}, {}, {}};
                if (const auto at = path.rfind("/controls/"); at != std::string::npos)
                    instance.declaration = path.substr(0, at);
                if (s.packet) {
                    // Consumers read the decoded packet from the declaring control, their ancestor.
                    if (instance.declaration.empty())
                        throw Failure("A packet !use must be an entry of a control's controls array", span);
                    // A definition's runtime name comes from its instantiation, so consumers could not find it.
                    if (instance.declaration.find("/controls/") == std::string::npos)
                        throw Failure("Declare a packet !use inside a named child control, not directly in a "
                                      "namespace definition: consumers find the decoded packet by that name",
                                      span);
                    const auto ownerPath = controlPath(instance.declaration);
                    instance.owner = ownerPath.substr(ownerPath.find_last_of('/') + 1);
                    packetOwners.push_back({instance.declaration, name, s.name});
                }
                const auto instancePath = controlPath(path + "/" + pointerKey(name));
                if (node.contains("alias"))
                    addAlias(node["alias"], instancePath, span);
                c.instanceSources[instancePath] = span;
                c.result.layout["instances"][instancePath] = {
                    {"structure", type}, {"transport", "Binding"}, {s.packet ? "packet" : "frame", s.frame}};
                c.result.symbols.push_back(
                    {name, "instance", type + (s.packet ? "; packet on " : "; frame in ") + s.binding, span});
                c.result.references.push_back({span, s.source});
                instances.emplace(name, instance);
                node = Json{{name, s.packet ? packetControl(instance) : frameControl(instance)}};
                c.result.mappings.push_back({path + "/" + pointerKey(name), span, name, {}});
                return;
            }
            if (std::any_of(s.fields.begin(), s.fields.end(), [](const Field& f) { return textField(f); }))
                throw Failure("Structure '" + type + "' has text fields; give it !transport(Binding, ...) or embed it "
                              "in a structure that has",
                              span);
            auto automatic = next[s.collection];
            for (const auto& field : s.fields)
                automatic = std::max(automatic, next[field.collection]);
            const auto requested =
                node.contains("start") ? allocation(node["start"]) : static_cast<int64_t>(automatic);
            if (requested < 0 || requested > 1000000)
                throw Failure("Start index must be 0..1000000", span);
            const auto start = static_cast<uint64_t>(requested);
            Instance instance{s, name, start, span, {}, {}, {}};
            if (const auto at = path.rfind("/controls/"); at != std::string::npos)
                instance.declaration = path.substr(0, at);
            Json fields = Json::object();
            std::set<std::pair<std::string, uint64_t>> slots;
            for (auto& f : s.fields) {
                auto index = start + f.slot;
                slots.insert({f.collection, index});
                fields[f.name] = {{"kind", f.kind},   {"collection_name", f.collection},
                                  {"index", index},   {"slot_offset", f.slot},
                                  {"scope", f.scope}, {"condition", f.condition}};
                if (f.kind == "radix") {
                    fields[f.name]["min"] = f.min;
                    fields[f.name]["max"] = f.max;
                    fields[f.name]["radix"] = f.radix;
                    fields[f.name]["multiplier"] = f.multiplier;
                    if (f.enumInfo.is_object())
                        fields[f.name]["enum"] = f.enumInfo;
                    if (f.transform.is_array())
                        fields[f.name]["transform"] = f.transform;
                }
                next[f.collection] = std::max(next[f.collection], index + 1);
            }
            for (auto& slot : slots)
                if (!allocated.insert(slot).second)
                    throw Failure("Instance overlaps an allocated collection slot", span);
            const auto instancePath = controlPath(path + "/" + pointerKey(name));
            if (node.contains("alias"))
                addAlias(node["alias"], instancePath, span);
            c.instanceSources[instancePath] = span;
            c.result.layout["instances"][instancePath] = {
                {"structure", type}, {"start_index", start}, {"fields", fields}};
            c.result.symbols.push_back(
                {name, "instance", type + "; start index " + std::to_string(start), span});
            c.result.references.push_back({span, s.source});
            instances.emplace(name, instance);
            node = Json{{name, generate(instance, path + "/" + pointerKey(name))}};
            c.result.mappings.push_back({path + "/" + pointerKey(name), span, name, {}});
            return;
        }
        if (node.is_object())
            for (auto it = node.begin(); it != node.end(); ++it)
                collect(it.value(), path + "/" + pointerKey(it.key()));
        else if (node.is_array())
            for (size_t i = 0; i < node.size(); ++i)
                collect(node[i], path + "/" + std::to_string(i));
    }
    static std::string slice(const std::string& property, uint64_t begin, uint64_t end) {
        // One slice pair per binding: nested slices inside further arithmetic are mangled natively.
        return "(('%." + std::to_string(end) + "s' * " + property + ") - ('%." + std::to_string(begin) + "s' * " +
               property + "))";
    }
    // Digits for a number: the slice is still a string, and only `+ 0` in the same expression
    // makes it an integer. Comparisons coerce a string, #collection_length and sizes do not.
    static std::string number(const std::string& property, uint64_t begin, uint64_t end) {
        return "(('%." + std::to_string(end) + "s' * " + property + ") - ('%." + std::to_string(begin) + "s' * " +
               property + ") + 0)";
    }
    static std::string sectionProperty(const std::string& section) {
        return "#__jxf_" + nativeMember(section);
    }
    static std::string packetHeap(const Json& packet, const std::string& section) {
        if (packet.value("frame_records", false))
            return sectionProperty(section);
        return packet.contains("heap_prefix") ? "#__jxheap_" + nativeMember(section) : "#__jxp";
    }
    static std::set<std::string> heapSections(const Structure& structure) {
        std::set<std::string> sections;
        for (const auto& field : structure.fields)
            if (textField(field) || arrayField(field))
                sections.insert(field.section);
        return sections;
    }
    static std::string heapText(int64_t entry) {
        return "#__jxh_t" + std::to_string(entry);
    }
    static void rawBinding(Json& control, const std::string& expression, const std::string& target,
                           const std::string& source = {}) {
        // Hand-written native slices: the expression analyzer has no string-format semantics.
        if (!control.contains("bindings"))
            control["bindings"] = Json::array();
        Json binding = {{"binding_type", "view"}, {"source_property_name", expression}, {"target_property_name", target},
                        {"__jx_verbatim", true}};
        if (!source.empty())
            binding["source_control_name"] = source;
        control["bindings"].push_back(std::move(binding));
    }
    // Slices go to a raw property first when the target needs a converted value.
    std::string sliceInto(Json& consumer, const std::string& expression, const std::string& target,
                          const std::string& source) {
        if (target != "#visible" && target != "#enabled") {
            rawBinding(consumer, expression, target, source);
            return target;
        }
        const auto raw = "#__jxr_" + std::to_string(bindingId++);
        rawBinding(consumer, expression, raw, source);
        consumer["property_bag"][raw] = 0;
        view(consumer, raw, target);
        return target;
    }
    Json frameControl(const Instance& i) {
        const auto& frame = i.structure.frame;
        const std::string binding = frame.at("binding"), header = frame.at("header");
        const auto latchName = "__jx_" + i.name + "_latch";
        // The HUD's own latch: visible only while the binding holds a new frame, and a
        // visibility_changed copy keeps the last one when other text replaces it.
        Json latch = {{"type", "panel"},
                      {"size", {0, 0}},
                      {"property_bag", {{"#preserved_text", ""}}},
                      {"bindings",
                       {{{"binding_name", binding}, {"binding_condition", "always"}},
                        {{"binding_name", binding},
                         {"binding_name_override", "#preserved_text"},
                         {"binding_condition", "visibility_changed"}},
                        {{"binding_type", "view"},
                         {"source_property_name", "((not (" + binding + " = #preserved_text)) and (('%." +
                                                      std::to_string(header.size()) + "s' * " + binding + ") = '" +
                                                      header + "'))"},
                         {"target_property_name", "#visible"},
                         {"binding_condition", "always"}}}}};
        Json control = {{"type", "panel"}, {"size", {0, 0}}, {"controls", {{{latchName, latch}}}},
                        {"property_bag", Json::object()}};
        for (const auto& section : frame.at("sections")) {
            const auto property = sectionProperty(section.at("name"));
            control["property_bag"][property] = "";
            rawBinding(control,
                       slice("#preserved_text", section.at("offset").get<uint64_t>(), section.at("end").get<uint64_t>()),
                       property, latchName);
        }
        const auto entries = frame.at("heap").size();
        if (entries) {
            // The heap copy starts at the last fixed byte (']' or ':'), so it stays text.
            const auto fixed = frame.at("fixed_size").get<uint64_t>();
            const auto width = frame.at("heap_length_width").get<uint64_t>();
            rawBinding(control, "(#preserved_text - ('%." + std::to_string(fixed - 1) + "s' * #preserved_text))",
                       "#__jxh", latchName);
            control["property_bag"]["#__jxh"] = "";
            control["property_bag"]["#__jxh_o0"] = 1;
            control["property_bag"]["#__jxh_f0"] = "%.1s";
            for (size_t k = 0; k < entries; ++k) {
                const auto n = std::to_string(k), next = std::to_string(k + 1);
                // offset(k+1) = offset(k) + W + len(k); each format string is its own property.
                rawBinding(control, "('%.' + (#__jxh_o" + n + " + " + std::to_string(width) + ") + 's')", "#__jxh_g" + n);
                rawBinding(control, "((#__jxh_g" + n + " * #__jxh) - (#__jxh_f" + n + " * #__jxh))", "#__jxh_l" + n);
                rawBinding(control, "(#__jxh_o" + n + " + " + std::to_string(width) + " + #__jxh_l" + n + ")",
                           "#__jxh_o" + next);
                rawBinding(control, "('%.' + #__jxh_o" + next + " + 's')", "#__jxh_f" + next);
                rawBinding(control, "((#__jxh_f" + next + " * #__jxh) - (#__jxh_g" + n + " * #__jxh))", heapText(int64_t(k)));
                control["property_bag"][heapText(int64_t(k))] = "";
            }
        }
        for (auto& binding : control["bindings"])
            binding.erase("__jx_verbatim");
        return control;
    }
    static std::string packetString(const std::string& kind, const Field& field) {
        return "#__jx" + kind + "_" + nativeMember(field.name);
    }
    static std::string variantPrefix(const Field& payload) {
        return payload.name.substr(0, payload.name.size() - std::string("Payload").size());
    }
    static std::string variantProperty(const Structure& packet, const Field& payload, const std::string& key) {
        // A shared base can read many case properties in a single expression.
        // Qualify only names that also occur in another variant of this packet.
        for (const auto& other : packet.fields)
            if (other.name != payload.name && other.variants.contains(key))
                return "#__jxv_" + std::to_string(payload.offset) + "_" + key;
        return "#__jxv_" + key;
    }
    std::string variantArrayName(const Structure& packet, const std::string& id, const std::string& path) {
        auto& aliases = rowAliases[packet.name];
        if (const auto it = aliases.find(id); it != aliases.end())
            return it->second;
        // Reserve frame-level array names even if their readers are lowered later.
        auto name = nativeMember(path);
        if (std::any_of(packet.fields.begin(), packet.fields.end(), [&](const auto& f) {
                return arrayField(f) && nativeMember(f.name) == name;
            }) || std::any_of(aliases.begin(), aliases.end(), [&](const auto& entry) { return entry.second == name; }))
            name = std::to_string(aliases.size()) + "_" + name;
        aliases.emplace(id, name);
        return name;
    }
    // Keep the boundary and data on one source to avoid combining a new
    // packet with a stale end offset. Only the resulting local slice is relayed.
    static std::string recordPrefix(uint64_t at, uint64_t width) {
        return "(('%.' + " + number("#__jxp", at, at + width) + " + 's') * #__jxp)";
    }
    // Test the same snapshot that is forwarded to each case.
    static std::string caseTest(const Json& tag, const std::string& frame, int64_t value) {
        const auto pos = tag.at("relative_offset").get<uint64_t>();
        const auto digits = tag.at("width").get<uint64_t>();
        auto id = std::to_string(value);
        if (pos != 2)
            return number(frame, pos, pos + digits) + " = " + id;
        if (id.size() < digits)
            id.insert(0, digits - id.size(), '0');
        return "'%." + std::to_string(pos + digits) + "s' * " + frame + " = '[1" + id + "'";
    }
    Json packetControl(const Instance& i) {
        const auto& packet = i.structure.frame;
        const std::string binding = packet.at("binding"), header = packet.at("header");
        const auto width = packet.at("address_width").get<uint64_t>();
        const auto headerCheck = "(('%." + std::to_string(header.size()) + "s' * " + binding + ") = '" + header + "')";
        // The instance control is the HUD's original latch, in its order: the live string, #visible
        // while a new packet differs from #preserved_text, then the visibility_changed copy. Decoders
        // run on the same transitions, so the whole-packet work happens once per packet. Like the
        // original slots they read the live string when it holds a packet, else the preserved one.
        Json control = {{"type", "panel"},
                        {"size", {0, 0}},
                        {"property_bag", {{"#preserved_text", ""}, {"#__jxok", false}, {"#__jxp", ""}}},
                        {"bindings",
                         {{{"binding_name", binding}, {"binding_condition", "always"}},
                          {{"binding_type", "view"},
                           {"source_property_name",
                            "((not (" + binding + " = #preserved_text)) and " + headerCheck + ")"},
                           {"target_property_name", "#visible"},
                           {"binding_condition", "always"}},
                          {{"binding_name", binding},
                           {"binding_name_override", "#preserved_text"},
                           {"binding_condition", "visibility_changed"}}}}};
        const auto decode = [&](const std::string& expression, const std::string& target) {
            rawBinding(control, expression, target);
            control["bindings"].back()["binding_condition"] = "visibility_changed";
        };
        decode(headerCheck, "#__jxok");
        decode("((('%.' + (#__jxok * 99999) + 's') * " + binding + ") + (('%.' + ((not #__jxok) * 99999) + 's') * "
               "#preserved_text))",
               "#__jxp");
        const auto heapSize = packet.at("heap_size_offset").get<uint64_t>();
        control["property_bag"]["#__jxhs"] = 0;
        decode(number("#__jxp", heapSize, heapSize + width), "#__jxhs");
        const bool records = packet.value("frame_records", false);
        std::string previous;
        for (const auto& frame : packet.at("frames")) {
            const auto property = sectionProperty(frame.at("name"));
            if (records) {
                if (previous.empty())
                    previous = "('%." + std::to_string(frame.at("offset").get<uint64_t>()) + "s' * #__jxp)";
                const auto end = frame.contains("end_at")
                                     ? recordPrefix(frame.at("end_at").get<uint64_t>(), width)
                                     : "#__jxp";
                control["property_bag"][property] = "";
                decode("(" + end + " - " + previous + ")", property);
                previous = end;
                continue;
            }
            control["property_bag"][property] = "";
            decode(slice("#__jxp", frame.at("offset").get<uint64_t>(), frame.at("end").get<uint64_t>()),
                   property);
        }
        if (packet.contains("heap_prefix")) {
            const auto sections = heapSections(i.structure);
            for (const auto& frame : packet.at("frames")) {
                const auto name = frame.at("name").get<std::string>();
                if (!sections.contains(name))
                    continue;
                const auto at = frame.at("directory_at").get<uint64_t>() + 2 * width;
                const auto start = number("#__jxp", at, at + width);
                const auto size = number("#__jxp", at + width, at + 2 * width);
                const auto heap = packetHeap(packet, name);
                const auto prefix = packet.at("heap_prefix").get<std::string>();
                control["property_bag"][heap] = "";
                // Read the bounds and data from the same packet. Separate offset bindings
                // could briefly slice a new packet with the previous packet's addresses.
                decode("(('" + prefix + "' + (('%.' + (" + start + " + " + size +
                           ") + 's') * #__jxp)) - (('%.' + " + start + " + 's') * #__jxp))", heap);
            }
        }
        const auto frameStart = [&](const Field& field) {
            for (const auto& frame : packet.at("frames"))
                if (frame.at("name") == field.section)
                    return frame.at("offset").get<uint64_t>();
            throw Failure("Missing packet frame", field.source);
        };
        for (const auto& field : i.structure.fields) {
            if (!field.variants.empty()) {
                // Select once at the packet latch. Unselected cases keep an empty input even
                // when the packet changes, so their view bindings see no new values.
                const auto& tag = packet.at("fields").at(variantPrefix(field) + "Type");
                const auto type = packetString("tag", field);
                const auto data = packetString("data", field);
                const auto frame = sectionProperty(field.section);
                const auto pos = tag.at("relative_offset").get<uint64_t>();
                control["property_bag"][type] = 0;
                decode(number(frame, pos, pos + tag.at("width").get<uint64_t>()), type);
                if (records) {
                    // A selector that watches both the tag and the frame can send a new
                    // frame to the previous case. Compare the encoded prefix directly
                    // when the tag follows the opening bracket and presence digit.
                    std::map<int64_t, std::string> cases;
                    for (const auto& [key, fields] : field.variants)
                        cases.emplace(tag.at("enum").at("members").at(key).get<int64_t>(), key);
                    for (const auto& [value, key] : cases) {
                        const auto property = variantProperty(i.structure, field, key);
                        control["property_bag"][property] = "";
                        const auto test = caseTest(tag, frame, value);
                        decode("(('%.' + ((" + test + ") * 99999) + 's') * " + frame + ")", property);
                    }
                    continue;
                }
                const auto start = control["bindings"].size();
                const auto at = field.offset - frameStart(field);
                control["property_bag"][data] = "";
                packetText(control, field, "", data, "", nativeMember(field.name), width,
                           [&](uint64_t b, uint64_t e) { return number(frame, at + b, at + e); }, false,
                           packetHeap(packet, field.section));
                for (auto k = start; k < control["bindings"].size(); ++k)
                    control["bindings"][k]["binding_condition"] = "visibility_changed";
                for (const auto& [key, fields] : field.variants) {
                    const auto property = variantProperty(i.structure, field, key);
                    const auto value = tag.at("enum").at("members").at(key).dump();
                    control["property_bag"][property] = "";
                    decode("(('%.' + ((" + type + " = " + value + ") * 99999) + 's') * " + data + ")", property);
                }
                continue;
            }
            if (!arrayField(field))
                continue;
            // Row count and the offset of row 0; rows slice the packet themselves.
            const auto frame = sectionProperty(field.section);
            const auto at = field.offset - frameStart(field);
            control["property_bag"][packetString("n", field)] = 0;
            control["property_bag"][packetString("a", field)] = 0;
            decode(number(frame, at, at + width), packetString("n", field));
            decode(number(frame, at + width, at + 2 * width), packetString("a", field));
        }
        for (auto& binding : control["bindings"])
            binding.erase("__jx_verbatim");
        return control;
    }
    // Relay stable frame headers and heap inputs to the owner.
    void relayPackets() {
        for (const auto& owner : packetOwners) {
            rowOwners.push_back(owner);
            auto& node = module.document.at(Json::json_pointer(owner.declaration));
            const auto& structure = module.structures.at(owner.structure);
            std::vector<std::pair<std::string, Json>> properties = {{"#__jxhs", 0}};
            for (const auto& frame : structure.frame.at("frames"))
                properties.push_back({sectionProperty(frame.at("name")), ""});
            std::set<std::string> heaps;
            for (const auto& field : structure.fields)
                if (arrayField(field)) {
                    heaps.insert(packetHeap(structure.frame, field.section));
                    properties.push_back({packetString("n", field), 0});
                    properties.push_back({packetString("a", field), 0});
                } else if (!field.variants.empty()) {
                    properties.push_back({packetString("tag", field), 0});
                    for (const auto& [key, fields] : field.variants)
                        properties.push_back({variantProperty(structure, field, key), ""});
                } else if (textField(field))
                    heaps.insert(packetHeap(structure.frame, field.section));
            if (!structure.frame.value("frame_records", false))
                for (const auto& heap : heaps)
                    properties.push_back({heap, ""});
            if (!node.contains("bindings"))
                node["bindings"] = Json::array();
            for (const auto& [property, initial] : properties) {
                node["property_bag"][property] = initial;
                node["bindings"].push_back({{"binding_type", "view"},
                                            {"source_control_name", owner.instance},
                                            {"source_property_name", property},
                                            {"target_property_name", property}});
            }
        }
    }
    static std::string rowProperty(const Field& field, uint64_t index, const std::string& kind) {
        return packetString(kind, field) + "_" + std::to_string(index);
    }
    // Templates may be lowered after the owner. Install gates before the owner's readers
    // once all constant subscripts are known. A missing slot has no live descendants.
    // Branch the heap relays to bound notification depth even when all slots are live.
    // Gate the address separately, since other heap entries can move.
    void staticRowGates() {
        for (const auto& owner : rowOwners) {
            if (!staticRows.contains(owner.structure) && !baseViews.contains(owner.structure) &&
                !columnViews.contains(owner.structure))
                continue;
            const auto& structure = module.structures.at(owner.structure);
            auto& parent = module.document.at(Json::json_pointer(owner.declaration));
            Json gates = Json::array();
            const auto bind = [&](const std::string& target, const std::string& expression, const Json& initial) {
                parent["property_bag"][target] = initial;
                gates.push_back({{"binding_type", "view"}, {"source_property_name", expression},
                                 {"target_property_name", target}});
            };
            for (const auto& [property, expression] : baseViews[owner.structure])
                bind(property, expression, "");
            for (const auto& [expression, property] : columnViews[owner.structure])
                bind(property, expression, "|");
            for (const auto& [name, array] : staticRows[owner.structure]) {
                Field field;
                field.name = name;
                const auto stride = array.stride;
                const auto at = array.at;
                const auto width = structure.frame.at("address_width").get<uint64_t>();
                std::vector<std::string> inputs;
                const auto& heap = array.input;
                if (array.inVariant)
                    bind(packetString("n", field), number(heap, at, at + width), 0);
                for (const auto& [index, needs] : array.slots) {
                    const auto live = rowProperty(field, index, "live");
                    bind(live, "(" + packetString("n", field) + " > " + std::to_string(index) + ")", false);
                    if (!needs.record)
                        continue;
                    const auto data = rowProperty(field, index, "data");
                    const auto offset = rowProperty(field, index, "offset");
                    // Use the rank among actual record readers. Indices can be sparse and
                    // presence-only slots have no heap binding to forward.
                    const auto fanout = array.inVariant ? 4 : 2;
                    const auto& input = inputs.empty() ? heap : inputs[(inputs.size() - 1) / fanout];
                    if (structure.frame.value("frame_records", false)) {
                        // Read count, address and row from the same snapshot. A separately
                        // notified offset can point into text while changing machines.
                        const auto count = number(input, at, at + width);
                        bind(data, "(('%.' + ((" + count + " > " + std::to_string(index) +
                                       ") * 99999) + 's') * " + input + ")", "");
                        const auto base = number(data, at + width, at + 2 * width);
                        const auto prefix = [&](uint64_t row) {
                            return "('%.' + (" + base + " + " + std::to_string(row * stride) + ") + 's') * " + data;
                        };
                        // Keep the row first for short numeric reads. Only text readers
                        // need its associated frame appended for frame-relative pointers.
                        bind(rowProperty(field, index, "record"),
                             "(':' + " + prefix(index + 1) + " - " + prefix(index) +
                                 (needs.text ? " + " + data : "") + ")", ":");
                        inputs.push_back(data);
                        continue;
                    }
                    bind(data, "(('%.' + (" + live + " * 99999) + 's') * " + input + ")", "");
                    bind(offset, "((" + packetString("a", field) + " + " + std::to_string(index * stride) +
                                     ") * " + live + ")", 0);
                    bind(rowProperty(field, index, "record"),
                         "((':' + (('%.' + (" + offset + " + " + std::to_string(stride) + ") + 's') * " +
                             data + ")) - (('%.' + " + offset + " + 's') * " + data + "))", ":");
                    inputs.push_back(data);
                }
            }
            // Packet relays are already installed. Put their dependent gates immediately
            // after them so same-control consumers see the new values in binding order.
            auto& bindings = parent["bindings"];
            auto at = bindings.begin();
            for (auto it = bindings.begin(); it != bindings.end(); ++it)
                if (it->value("source_control_name", "") == owner.instance &&
                    it->value("target_property_name", "").starts_with("#__jx"))
                    at = it + 1;
            bindings.insert(at, gates.begin(), gates.end());
        }
    }
    static int64_t arrayLength(const Structure& structure, const std::string& member) {
        std::set<int64_t> indices;
        const auto prefix = member + "[";
        for (const auto& field : structure.fields)
            if (field.name.starts_with(prefix))
                indices.insert(std::stoll(field.name.substr(prefix.size())));
        return indices.empty() ? -1 : int64_t(indices.size());
    }
    static std::string columnKey(const Json& ref, const std::string& member, size_t bracket) {
        return Json::array({ref.at("instance"), ref.value("parameter", ""), member.substr(0, bracket)}).dump();
    }

    // Fixed scalar arrays are contiguous on the wire. Keep the shared slice textual even for
    // all-zero columns. Its unique marker also makes prefix subtraction safe for repeated digits.
    std::string packetNumber(const Structure& structure, const Json& ref, const Field& field,
                             const std::string& input, uint64_t at) {
        const std::string member = ref.at("member");
        const auto bracket = member.rfind('[');
        if (bracket == std::string::npos || !member.ends_with(']') || !structure.frame.value("frame_records", false))
            return number(input, at, at + field.width);
        const auto reads = columnReads.find(columnKey(ref, member, bracket));
        if (reads == columnReads.end() || reads->second.size() < 2)
            return number(input, at, at + field.width);
        const auto index = std::stoull(member.substr(bracket + 1));
        const auto first = *reads->second.begin(), last = *reads->second.rbegin();
        if (index < first || index > last)
            return number(input, at, at + field.width);
        const auto begin = at - (index - first) * field.width;
        const auto end = at + (last - index + 1) * field.width;
        const auto prefix = [](const std::string& property, uint64_t stop) {
            return "('%." + std::to_string(stop) + "s' * " + property + ")";
        };
        auto& views = columnViews[structure.name];
        const auto expression = "('|' + " + prefix(input, end) + " - " + prefix(input, begin) + ")";
        const auto& column = views.try_emplace(expression, "#__jxcol_" + std::to_string(views.size())).first->second;
        const auto offset = 1 + at - begin;
        const auto left = index == first ? "'|'" : prefix(column, offset);
        const auto right = index == last ? column : prefix(column, offset + field.width);
        return "(" + right + " - " + left + " + 0)";
    }

    std::string packetRef(const Structure& structure, const Json& r, Json& consumer, const std::string& requestedTarget,
                          const std::string& source) {
        const auto span = getSpan(r.at("source"));
        const std::string member = r.at("member"), info = r.value("info", "");
        auto target = requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
        const auto& packet = structure.frame;
        if (info == "heap_size") {
            view(consumer, "#__jxhs", target, source);
            return target;
        }
        // Static rows start with a colon and address the packet heap. A variant starts
        // with the three-byte text lead and carries its own heap after the record.
        const auto recordField = [&](const Field& value, const std::string& record, uint64_t lead,
                                     const std::string& heap, const std::string& id, uint64_t heapStart = 0) {
            c.result.references.push_back({getSpan(r.at("member_source")), value.source});
            const auto at = lead + value.offset;
            if (textField(value)) {
                if (info == "max_length") {
                    if (value.max < 0)
                        throw Failure("Unbounded string has no !max_length", span);
                    return std::to_string(value.max);
                }
                const auto width = packet.at("address_width").get<uint64_t>();
                const auto digits = [&](uint64_t b, uint64_t e) {
                    auto result = number(record, at + b, at + e);
                    if (heapStart && (b == 0 || (value.kind == "heap" && b == width)))
                        result = "(" + result + " + " + std::to_string(heapStart) + ")";
                    return result;
                };
                return packetText(consumer, value, info, target, source, id, width, digits, false, heap);
            }
            if (!info.empty())
                throw Failure("!" + info + " takes a string or an array", span);
            const auto digits = packetNumber(structure, r, value, record, at);
            if (!value.min)
                return sliceInto(consumer, digits, target, source);
            const auto raw = "#__jxr_" + std::to_string(bindingId++);
            consumer["property_bag"][raw] = 0;
            rawBinding(consumer, digits, raw, source);
            view(consumer, "(" + raw + " + " + std::to_string(value.min) + ")", target);
            return target;
        };
        const auto staticRow = [&](const Field& array, const std::string& path, const std::string& input,
                                   uint64_t at, uint64_t stride, bool inVariant) -> std::string {
            const auto end = member.find(']', path.size());
            const auto index = std::stoull(member.substr(path.size() + 1, end - path.size() - 1));
            if (index >= uint64_t(array.max))
                throw Failure("ResizableArray index out of bounds for '" + array.name + "'", span);
            auto& slots = staticRows[structure.name][array.name];
            slots.input = input;
            slots.stride = stride;
            slots.at = at;
            slots.inVariant = inVariant;
            auto& needs = slots.slots[index];
            if (r.value("present", false) && end + 1 == member.size() && info.empty()) {
                view(consumer, rowProperty(array, index, "live"), target, source);
                return target;
            }
            if (end + 1 == member.size() || member[end + 1] != '.' || r.value("present", false))
                throw Failure("Select a row field or .present after the index", span);
            const auto key = member.substr(end + 2);
            const auto leaf = std::find_if(array.rows.begin(), array.rows.end(),
                                           [&](const auto& f) { return f.name == key; });
            if (leaf == array.rows.end())
                throw Failure("Unknown row field '" + key + "'", span);
            if (info != "max_length")
                needs.record = true;
            const auto record = rowProperty(array, index, "record");
            if (packet.value("frame_records", false)) {
                needs.text |= textField(*leaf) && info.empty();
                return recordField(*leaf, record, 1, record, nativeMember(array.name + "." + std::to_string(index) + "." + key), 1 + stride);
            }
            return recordField(*leaf, record, 1, rowProperty(array, index, "data"), nativeMember(member));
        };
        if (member.find('[') != std::string::npos && !r.contains("row_index")) {
            for (const auto& array : structure.fields) {
                if (!arrayField(array) || !member.starts_with(array.name + "["))
                    continue;
                const auto& layout = packet.at("fields").at(array.name);
                return staticRow(array, array.name, packetHeap(packet, array.section),
                                 layout.at("relative_offset"), layout.at("stride"), false);
            }
        }
        for (const auto& field : structure.fields) {
            if (field.variants.empty())
                continue;
            const auto prefix = variantPrefix(field);
            if (member == prefix + "Type" && info.empty()) {
                view(consumer, packetString("tag", field), target, source);
                return target;
            }
            if (!member.starts_with(prefix + "!"))
                continue;
            const auto dot = member.find('.', prefix.size() + 1);
            const auto key = member.substr(prefix.size() + 1, dot - prefix.size() - 1);
            const auto leaf = member.substr(dot + 1);
            const bool concrete = field.variants.contains(key);
            if (!concrete && !module.structures.contains(key))
                throw Failure("Invalid variant cast to '" + key + "'", span);
            const auto& declared = concrete ? field.variants.at(key) : module.structures.at(key).fields;
            const auto arrayMember = std::find_if(declared.begin(), declared.end(), [&](const auto& item) {
                return arrayField(item) && leaf.starts_with(item.name + "[");
            });
            const auto path = arrayMember == declared.end() ? leaf : arrayMember->name;
            const auto& layout = packet.at("fields").at(field.name);
            const auto lead = packet.value("frame_records", false)
                                  ? layout.at("relative_offset").get<uint64_t>()
                                  : 3;
            // Group the descendants of a shared base by the actual offset of this member.
            std::map<uint64_t, std::vector<std::string>> inputs;
            const Field* value = nullptr;
            std::string first;
            for (const auto& [name, fields] : field.variants) {
                if (name != key) {
                    if (concrete || !module.structures.contains(name))
                        continue;
                    const auto& bases = module.structures.at(name).bases;
                    if (std::find(bases.begin(), bases.end(), key) == bases.end())
                        continue;
                }
                const auto it = std::find_if(fields.begin(), fields.end(),
                                             [&](const auto& item) { return item.name == path; });
                if (it == fields.end() || (!value && !concrete &&
                    std::none_of(declared.begin(), declared.end(), [&](const auto& f) { return f.name == path; })))
                    throw Failure("Unknown variant member '" + key + "." + path + "'", span);
                if (!value) {
                    value = &*it;
                    first = name;
                }
                inputs[it->offset].push_back(name);
            }
            if (!value)
                throw Failure("Invalid variant cast to '" + key + "'", span);
            const auto input = [&](const std::vector<std::string>& cases) {
                if (cases.size() == 1)
                    return variantProperty(structure, field, cases.front());
                // Unselected cases already hold empty strings. Reuse those selectors
                // instead of parsing a second chain of tag comparisons on the owner.
                std::string combined;
                for (const auto& name : cases)
                    combined += (combined.empty() ? "" : " + ") + variantProperty(structure, field, name);
                auto& views = baseViews[structure.name];
                const auto expression = "(" + combined + ")";
                for (const auto& [name, existing] : views)
                    if (existing == expression)
                        return name;
                const auto name = "#__jxbase_" + std::to_string(views.size());
                views[name] = expression;
                return name;
            };
            if (inputs.size() > 1) {
                // A secondary base can start at different offsets in different cases.
                if (value->kind != "radix" || !info.empty() || leaf != path || r.value("present", false))
                    throw Failure("Cast to a concrete case for a non-numeric field at different offsets", span);
                std::string sum;
                for (const auto& [offset, cases] : inputs)
                    sum += number(input(cases), lead + offset, lead + offset + value->width) + " + ";
                return sliceInto(consumer, "(" + sum + std::to_string(value->min) + ")", target, source);
            }
            const auto prop = input(inputs.begin()->second);
            const auto id = field.name + "." + key + "." + path;
            if (arrayField(*value)) {
                const auto at = lead + value->offset;
                const auto width = packet.at("address_width").get<uint64_t>();
                if (leaf == path) {
                    if (info == "max_length")
                        return std::to_string(value->max);
                    if (info == "length")
                        return sliceInto(consumer, number(prop, at, at + width), target, source);
                    throw Failure("Select a variant array row or take its !length", span);
                }
                if (r.contains("row_index"))
                    throw Failure("Variant array rows need a compile-time index", span);
                auto array = *value;
                array.name = variantArrayName(structure, id, path);
                const auto stride = layout.at("variants").at(first).at("fields").at(path).at("stride");
                return staticRow(array, member.substr(0, member.find('[')), prop, at, stride, true);
            }
            if (leaf != path || r.value("present", false))
                throw Failure("Expected a ResizableArray field", span);
            return recordField(*value, prop, lead, prop, nativeMember(id));
        }
        if (r.value("present", false)) {
            if (!info.empty())
                throw Failure("!" + info + " takes a field, not .present", span);
            for (const auto& frame : packet.at("frames"))
                if (frame.at("name") == member) {
                    const auto relative = frame.at("presence_offset").get<uint64_t>() - frame.at("offset").get<uint64_t>();
                    return sliceInto(consumer, slice(sectionProperty(member), relative, relative + 1), target, source);
                }
            throw Failure("Packet presence belongs to a frame: !ref(packet.Frame.present)", span);
        }
        if (const auto row = member.find("[#]"); row != std::string::npos)
            return rowRef(structure, r, member.substr(0, row), member.substr(row + 3), consumer, target, source);
        const auto found = std::find_if(structure.fields.begin(), structure.fields.end(),
                                        [&](const auto& f) { return f.name == member; });
        if (found != structure.fields.end() && !found->variants.empty() && packet.value("frame_records", false))
            throw Failure("Read a FrameRecords variant through !cast", span);
        if (found != structure.fields.end() && arrayField(*found)) {
            c.result.references.push_back(
                {r.contains("member_source") ? getSpan(r.at("member_source")) : span, found->source});
            if (info == "max_length")
                return std::to_string(found->max);
            if (info == "length") {
                view(consumer, packetString("n", *found), target, source);
                return target;
            }
            throw Failure("'" + member + "' is a ResizableArray; read a row as " + member +
                              "[index].Field, or take its !length",
                          span);
        }
        if (found == structure.fields.end()) {
            if (const auto length = arrayLength(structure, member); length >= 0) {
                if (info == "length" || info == "max_length")
                    return std::to_string(length);
                throw Failure("'" + member + "' is an array; index it or take its !length", span);
            }
            throw Failure("Unknown member '" + member + "'", span);
        }
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, found->source});
        if (!info.empty()) {
            if (!textField(*found))
                throw Failure("!" + info + " takes a string or an array; '" + member + "' is a number", span);
            if (info == "max_length") {
                if (found->max < 0)
                    throw Failure("'" + member + "' is an unbounded ResizableString; it has no !max_length",
                                  span);
                return std::to_string(found->max);
            }
        }
        const auto frameStart = [&](const Field& field) {
            for (const auto& frame : packet.at("frames"))
                if (frame.at("name") == field.section)
                    return frame.at("offset").get<uint64_t>();
            throw Failure("Missing packet frame", field.source);
        };
        if (textField(*found)) {
            const auto at = found->offset - frameStart(*found);
            return packetText(consumer, *found, info, target, source, nativeMember(found->name),
                              packet.at("address_width").get<uint64_t>(), [&](uint64_t begin, uint64_t end) {
                                  return number(sectionProperty(found->section), at + begin, at + end);
                              }, false, packetHeap(packet, found->section));
        }
        const auto direct = [&](const Field& field) {
            const auto begin = field.offset - frameStart(field);
            return packetNumber(structure, r, field, sectionProperty(field.section), begin);
        };
        if (!found->transform.is_array() && found->min == 0)
            return sliceInto(consumer, direct(*found), target, source);
        // Decode raw digits first; offsets and transforms apply in a second binding.
        const Instance generic{structure, "", 0, span, {}, {}, {}};
        const auto expression = fieldTransform(
            generic, *found,
            [&](const Field& field) {
                const auto raw = "#__jxr_" + std::to_string(bindingId++);
                rawBinding(consumer, direct(field), raw, source);
                consumer["property_bag"][raw] = 0;
                return field.min == 0 ? raw : "(" + raw + " + " + std::to_string(field.min) + ")";
            },
            consumer);
        view(consumer, expression, target);
        return target;
    }
    static std::string rowCollection(const Structure& structure, const Field& field) {
        return "jx_rows_" + structure.name + "_" + nativeMember(field.name);
    }
    // Decode only the pointers the reader needs. A length-only read never touches the heap.
    template <typename Slice>
    std::string packetText(Json& consumer, const Field& field, const std::string& info,
                           const std::string& target, const std::string& source, const std::string& id,
                           uint64_t width, Slice digits, bool row, const std::string& heap) {
        if (module.optimization.decoders && info == "length") {
            const auto at = field.kind == "string" ? width : width * 2;
            return sliceInto(consumer, digits(at, at + width), target, row ? "" : source);
        }
        // Both addresses and the text are available in the same source bag. Decode
        // them together so a changed record never notifies three independent readers.
        // Runtime grid indices use a local record and a separate heap source.
        if (module.optimization.decoders && !row && field.kind == "heap" && info.empty()) {
            const auto start = digits(0, width);
            const auto end = digits(width, 2 * width);
            const auto begin = target == "#texture" ? "(" + start + " + 3)" : start;
            rawBinding(consumer, "((('%.' + " + end + " + 's') * " + heap +
                                     ") - (('%.' + " + begin + " + 's') * " + heap + "))", target, source);
            return target;
        }
        const std::string prefix = row ? "#__jxr" : "#__jx";
        const auto o = prefix + "o_" + id, e = prefix + "e_" + id, n = prefix + "c_" + id;
        if (!consumer.contains("bindings"))
            consumer["bindings"] = Json::array();
        auto& bag = consumer["property_bag"];
        const auto read = [&](const std::string& property, uint64_t offset) {
            if (!bag.contains(property)) {
                bag[property] = 0;
                rawBinding(consumer, digits(offset, offset + width), property, row ? "" : source);
            }
        };
        if (info == "length") {
            read(n, field.kind == "string" ? width : width * 2);
            view(consumer, n, target);
            return target;
        }
        read(o, 0);
        if (field.kind != "string")
            read(e, width);
        else if (!bag.contains(e)) {
            bag[e] = 0;
            rawBinding(consumer, "(" + o + " + " + std::to_string(3 + field.max) + ")", e);
        }
        if (info == "byte_length") {
            view(consumer, "(" + e + " - " + o + " - 3)", target);
            return target;
        }
        if (!source.empty() && !bag.contains(heap)) {
            bag[heap] = "";
            rawBinding(consumer, heap, heap, source);
        }
        const auto begin = target == "#texture" ? "(" + o + " + 3)" : o;
        rawBinding(consumer,
                   "((('%.' + " + e + " + 's') * " + heap + ") - (('%.' + " + begin + " + 's') * " + heap + "))", target);
        return target;
    }
    std::string rowRef(const Structure& structure, const Json& r, const std::string& arrayName,
                       std::string rowMember, Json& consumer, const std::string& target,
                       const std::string& source) {
        const auto span = getSpan(r.at("source"));
        const std::string info = r.value("info", "");
        const auto array = std::find_if(structure.fields.begin(), structure.fields.end(),
                                        [&](const auto& f) { return f.name == arrayName; });
        if (array == structure.fields.end() || !arrayField(*array))
            throw Failure("A runtime index selects a row of a ResizableArray; '" + arrayName + "' is not one",
                          span);
        if (!rowMember.starts_with("."))
            throw Failure("Name a row field: " + arrayName + "[index].Field", span);
        rowMember.erase(0, 1);
        const auto field = std::find_if(array->rows.begin(), array->rows.end(),
                                        [&](const auto& f) { return f.name == rowMember; });
        if (field == array->rows.end())
            throw Failure("Unknown row field '" + rowMember + "'", span);
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, field->source});
        const auto width = structure.frame.at("address_width").get<uint64_t>();
        const auto stride = structure.frame.at("fields").at(array->name).at("stride").get<uint64_t>();
        // The index is any runtime expression; reads with the same index share one row base.
        std::string index = "(";
        for (const auto& part : r.at("row_index"))
            index += (part.is_object() ? ref(part, consumer) : part.get<std::string>()) + " ";
        index += ")";
        uint64_t hash = 14695981039346656037ull;
        for (unsigned char byte : array->name + index) {
            hash ^= byte;
            hash *= 1099511628211ull;
        }
        const auto key = std::to_string(hash);
        const auto base = packetString("b", *array) + "_" + key;
        // Both keys exist before the reference is taken: ordered_map insertions move its entries.
        if (!consumer.contains("bindings"))
            consumer["bindings"] = Json::array();
        if (!consumer.contains("property_bag"))
            consumer["property_bag"] = Json::object();
        auto& bag = consumer["property_bag"];
        const auto heap = packetHeap(structure.frame, array->section);
        if (!source.empty() && !bag.contains(heap)) {
            bag[heap] = "";
            rawBinding(consumer, heap, heap, source);
        }
        if (!bag.contains(packetString("a", *array))) {
            bag[packetString("a", *array)] = 0;
            rawBinding(consumer, packetString("a", *array), packetString("a", *array), source);
        }
        if (!bag.contains(base)) {
            bag[base] = 0;
            view(consumer,
                 "(" + packetString("a", *array) + " + (" + index + " * " + std::to_string(stride) + "))",
                 base);
        }
        const auto record = packetString("row", *array) + "_" + key;
        if (!bag.contains(record)) {
            // The colon keeps all-digit records as text and makes each prefix unique even in runs of zeros.
            bag[record] = "";
            rawBinding(consumer,
                       "((':' + (('%.' + (" + base + " + " + std::to_string(stride) +
                           ") + 's') * " + heap + ")) - (('%.' + " + base + " + 's') * " + heap + "))",
                       record);
        }
        const auto rowSlice = [&](uint64_t begin, uint64_t end) {
            return number(record, begin + 1, end + 1);
        };
        if (field->kind == "radix") {
            if (!info.empty())
                throw Failure("!" + info + " takes a string or an array; '" + rowMember + "' is a number",
                              span);
            const auto raw = field->min == 0 ? target : "#__jxr_" + std::to_string(bindingId++);
            rawBinding(consumer, rowSlice(field->offset, field->offset + field->width), raw);
            if (field->min != 0) {
                bag[raw] = 0;
                view(consumer, "(" + raw + " + " + std::to_string(field->min) + ")", target);
            }
            return target;
        }
        if (info == "max_length") {
            if (field->max < 0)
                throw Failure("'" + rowMember + "' is an unbounded ResizableString; it has no !max_length",
                              span);
            return std::to_string(field->max);
        }
        const auto id = nativeMember(array->name + "." + field->name) + "_" + key;
        return packetText(
            consumer, *field, info, target, source, id, width,
            [&](uint64_t begin, uint64_t end) {
                return rowSlice(field->offset + begin, field->offset + end);
            },
            true, heap);
    }
    struct PacketPlan {
        std::string owner, property;
        size_t reads = 0;
        bool sameControl = true;
    };
    std::map<std::string, PacketPlan> packetPlans;
    std::map<std::string, Json> packetDecoders;

    // A local index is relative to the current control. Two different grids can both spell it
    // #collection_index, so their reads must never be merged by expression text alone.
    static std::string packetKey(const Json& reference, const std::string& path) {
        Json key = {reference.at("instance"), reference.value("parameter", ""), reference.at("member"),
                    reference.value("info", ""), reference.value("present", false)};
        if (reference.contains("row_index")) {
            auto index = reference.at("row_index");
            for (auto& part : index)
                if (part.is_object()) {
                    part.erase("source");
                    part.erase("member_source");
                    part.erase("context_source");
                }
            key.push_back(path);
            key.push_back(index);
        }
        return key.dump();
    }
    static std::string parentControl(const std::string& path) {
        const auto at = path.rfind("/controls/");
        return at == std::string::npos ? "" : path.substr(0, at);
    }
    void planPacketReads(const std::string& root) {
        columnReads.clear();
        packetPlans.clear();
        packetDecoders.clear();
        if (!module.optimization.placement || module.languageVersion < 10)
            return;
        for (auto it = module.directives.lower_bound(root + "/");
             it != module.directives.end() && it->starts_with(root + "/"); ++it) {
            const auto& path = *it;
            const auto ptr = Json::json_pointer(path);
            if (!module.document.contains(ptr))
                continue;
            const auto& directive = module.document.at(ptr);
            if (!directive.is_object())
                continue;
            const auto at = path.rfind("/controls/");
            const auto key = at == std::string::npos ? at : path.find('/', at + 10);
            const auto control = key == std::string::npos ? root : path.substr(0, path.find('/', key + 1));
            const std::function<void(const Json&)> record = [&](const Json& r) {
                if (r.is_object() && r.contains("lookup")) {
                    for (const auto& part : r.at("index"))
                        record(part);
                    return;
                }
                if (!r.is_object() || r.value("__jx", "") != "ref" || !r.contains("instance"))
                    return;
                const std::string member = r.at("member");
                const auto bracket = member.rfind('[');
                if (module.optimization.decoders && !r.contains("row_index") && member.ends_with(']') &&
                    bracket != std::string::npos) {
                    const auto index = member.substr(bracket + 1, member.size() - bracket - 2);
                    if (!index.empty() && index.size() <= 10 && index.find_first_not_of("0123456789") == std::string::npos)
                        columnReads[columnKey(r, member, bracket)].insert(std::stoull(index));
                }
                auto& plan = packetPlans[packetKey(r, control)];
                if (plan.reads++ == 0)
                    plan.owner = control;
                if (plan.owner != control)
                    plan.sameControl = false;
                while (!plan.owner.empty() && plan.owner != control &&
                       !control.starts_with(plan.owner + "/controls/"))
                    plan.owner = parentControl(plan.owner);
            };
            if (directive.value("__jx", "") == "expr") {
                for (const auto& part : directive.at("pieces"))
                    record(part);
            } else
                record(directive);
        }
    }
    std::string placedPacketRef(const Structure& structure, const Json& r, Json& consumer,
                                const std::string& target, const std::string& source) {
        const auto emit = [&](Json& node, const std::string& result, const std::string& from) {
            const auto first = node.contains("bindings") ? node["bindings"].size() : 0;
            auto decoded = packetRef(structure, r, node, result, from);
            if (!from.empty() && node.contains("bindings"))
                for (auto i = first; i < node["bindings"].size(); ++i)
                    if (node["bindings"][i].value("source_control_name", "") == from)
                        node["bindings"][i]["resolve_ancestor_scope"] = true;
            return decoded;
        };
        const auto it = packetPlans.find(packetKey(r, currentPath));
        const std::string member = r.at("member"), info = r.value("info", "");
        // Each static slot already shares one presence test on the owner. Forward
        // its boolean directly, including when both visible and enabled use it.
        if (r.value("present", false) && member.find('[') != std::string::npos)
            return emit(consumer, target, source);
        if (it == packetPlans.end() || it->second.reads < 2 || target == "#texture" || info == "max_length" ||
            info == "heap_size" || (info == "length" && arrayLength(structure, member) >= 0))
            return emit(consumer, target, source);
        auto& plan = it->second;
        const bool local = currentPath == plan.owner;
        // A definition has no stable runtime name. Stay local across dynamic definition boundaries.
        if (plan.owner.empty() || (!local && parentControl(plan.owner).empty()))
            return emit(consumer, target, source);
        auto owner = controlPath(plan.owner);
        owner = owner.substr(owner.rfind('/') + 1);
        if (owner.empty() || owner.starts_with('$'))
            return emit(consumer, target, source);
        for (auto p = parentControl(currentPath); !local && p != plan.owner; p = parentControl(p)) {
            const auto path = controlPath(p);
            if (p.empty() || path.substr(path.rfind('/') + 1) == owner)
                return emit(consumer, target, source);
        }
        if (plan.property.empty() && plan.sameControl && !target.empty() && target != "#visible" &&
            target != "#enabled") {
            plan.property = emit(consumer, target, source);
            return plan.property;
        }
        if (plan.property.empty()) {
            plan.property = "#__jxshared_" + std::to_string(bindingId++);
            auto& decoder = plan.sameControl ? consumer : packetDecoders[plan.owner];
            if (decoder.is_null())
                decoder = Json::object();
            decoder["property_bag"][plan.property] = 0;
            const bool onOwner = !r.contains("parameter") &&
                                 instances.at(r.at("instance").get<std::string>()).declaration == plan.owner;
            emit(decoder, plan.property, onOwner ? "" : source);
        }
        if (local && target.empty())
            return plan.property;
        const auto result = target.empty() ? "#jx_ref_" + std::to_string(bindingId++) : target;
        view(consumer, plan.property, result, local ? "" : owner);
        if (!local)
            consumer["bindings"].back()["resolve_ancestor_scope"] = true;
        return result;
    }
    std::string frameRef(const Structure& structure, const Json& r, Json& consumer,
                         const std::string& requestedTarget, const std::string& source) {
        if (structure.packet)
            return placedPacketRef(structure, r, consumer, requestedTarget, source);
        const auto span = getSpan(r.at("source"));
        if (r.contains("info"))
            throw Failure("!" + r.at("info").get<std::string>() + " needs a language 10 packet structure", span);
        const std::string member = r.at("member");
        auto target = requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
        const auto& frame = structure.frame;
        if (r.value("present", false)) {
            for (const auto& section : frame.at("sections"))
                if (section.at("name") == member) {
                    const auto relative = section.at("presence_offset").get<uint64_t>() - section.at("offset").get<uint64_t>();
                    return sliceInto(consumer, slice(sectionProperty(member), relative, relative + 1), target, source);
                }
            throw Failure("Frame presence belongs to a section: !ref(frame.Section.present)", span);
        }
        const auto found = std::find_if(structure.fields.begin(), structure.fields.end(),
                                        [&](const auto& f) { return f.name == member; });
        if (found == structure.fields.end())
            throw Failure("Unknown member '" + member + "'", span);
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, found->source});
        const auto sectionStart = [&](const Field& field) {
            for (const auto& section : frame.at("sections"))
                if (section.at("name") == field.section)
                    return section.at("offset").get<uint64_t>();
            throw Failure("Missing frame section", field.source);
        };
        const auto direct = [&](const Field& field) {
            if (field.kind == "heap")
                return heapText(field.heap);
            const auto begin = field.offset - sectionStart(field);
            return slice(sectionProperty(field.section), begin, begin + field.width);
        };
        if (found->kind != "radix" || (!found->transform.is_array() && found->min == 0)) {
            if (found->kind == "heap") {
                view(consumer, direct(*found), target, source);
                return target;
            }
            return sliceInto(consumer, direct(*found), target, source);
        }
        // Decode raw digits first; offsets and transforms apply in a second binding.
        const Instance generic{structure, "", 0, span, {}, {}, {}};
        const auto expression = fieldTransform(
            generic, *found,
            [&](const Field& field) {
                const auto raw = "#__jxr_" + std::to_string(bindingId++);
                rawBinding(consumer, direct(field), raw, source);
                consumer["property_bag"][raw] = 0;
                return field.min == 0 ? raw : "(" + raw + " + " + std::to_string(field.min) + ")";
            },
            consumer);
        view(consumer, expression, target);
        return target;
    }
    std::string readerName(const Instance& i, const Field& f) const {
        return "__jx_" + i.name + "_slot_" + std::to_string(f.slot);
    }
    std::string rawFieldExpression(const Field& f) const {
        const std::string payload = "#jx_payload";
        const auto minimum = f.min == -2147483648LL ? "#jx_int_min" : std::to_string(f.min);
        if (f.radix == 1)
            return "(" + minimum + " + 0)";
        if (f.radix == 2 && f.multiplier == 1)
            // Integer comparisons convert operands to float32 in native JSONUI.
            // Compare the small integer remainder, never adjacent large payloads.
            return "(1 - (" + payload + " - (" + payload + " / 2) * 2 = 0) * 1 + " + minimum + ")";
        if (f.radix == SlotCapacity)
            return "(" + payload + " + " + minimum + ")";
        if (f.radix > (uint64_t{1} << 31)) {
            // Such a radix owns the entire slot. Its signed threshold is
            // representable; subtract before comparing to preserve exactness.
            const auto base =
                std::to_string(static_cast<int64_t>(f.radix) - static_cast<int64_t>(SlotCapacity));
            return "(" + payload + " + " + minimum + " - (" + payload +
                   " < 0) * "
                   "(1 - (" +
                   payload + " - " + base + " < 0) * 1) * " + base + ")";
        }
        if (f.multiplier == (uint64_t{1} << 31))
            return "((" + payload + " < 0) * 1 + " + minimum + ")";
        if (f.radix == (uint64_t{1} << 31)) {
            const std::string digit = f.multiplier == 1
                                          ? payload + " - (" + payload + " < 0) * #jx_int_min"
                                          : "(" + payload + " / 2) + (" + payload +
                                                " < 0) * #jx_int_min - "
                                                "(" +
                                                payload + " - (" + payload + " / 2) * 2 < 0) * 1";
            return "(" + digit + " + " + minimum + ")";
        }
        const auto multiplier = std::to_string(f.multiplier), radix = std::to_string(f.radix);
        const std::string quotient = f.multiplier == 1 ? payload : "(" + payload + " / " + multiplier + ")";
        std::string digit = quotient + " - (" + quotient + " / " + radix + ") * " + radix;
        const auto correction = (SlotCapacity / f.multiplier) % f.radix;
        if (correction)
            digit += " + (" + payload + " < 0) * " + std::to_string(correction);
        const auto remainder = SlotCapacity % f.multiplier;
        if (f.multiplier > 1)
            digit += " - (" + payload + " < 0) * (" + payload + " - " + quotient + " * " + multiplier +
                     " + " + std::to_string(remainder) + " < 0) * 1";
        return "((" + digit + ") + ((" + digit + ") < 0) * " + radix + " + " + minimum + ")";
    }
    std::string fieldTransform(const Instance& instance, const Field& f,
                               const std::function<std::string(const Field&)>& raw, Json& reader,
                               size_t depth = 0) {
        if (depth > 128)
            throw Failure("Maximum transform dependency depth exceeded", f.source);
        const auto decoded = raw(f);
        if (!f.transform.is_array())
            return decoded;
        std::string result = "(";
        for (const auto& piece : f.transform) {
            if (piece.is_object()) {
                if (piece.value("__jx", "") == "transform_parameter")
                    result += decoded;
                else {
                    const auto name = piece.at("member").get<std::string>();
                    const auto found =
                        std::find_if(instance.structure.fields.begin(), instance.structure.fields.end(),
                                     [&](const Field& field) { return field.name == name; });
                    if (found == instance.structure.fields.end())
                        throw Failure("Unknown transform field '" + name + "'", f.source);
                    result += fieldTransform(instance, *found, raw, reader, depth + 1);
                }
            } else {
                const auto token = piece.get<std::string>();
                const auto literal = Json::parse(token, nullptr, false);
                if (literal.is_number_float() || literal.is_string() || literal.is_boolean()) {
                    // The expression reads another control's property bag. A typed
                    // definition variable retains the literal in the consumer scope.
                    const auto property = "$jx_transform_" + std::to_string(bindingId++);
                    reader[property] = literal;
                    result += property;
                } else {
                    if (literal.is_number_integer() &&
                        (literal.get<int64_t>() < -2147483648LL || literal.get<int64_t>() > 2147483647LL))
                        throw Failure("Transform integer literals must fit signed int32; use an explicit "
                                      "float when needed",
                                      f.source);
                    result += token;
                }
            }
            result += " ";
            if (result.size() > 131072)
                throw Failure("Expanded transform expression exceeds 131072 bytes", f.source);
        }
        return nativeExpression(result + ")");
    }
    std::set<std::string> transformDependencies(const Instance& instance, const Field& field) const {
        std::set<std::string> dependencies;
        std::function<void(const Field&)> visit = [&](const Field& leaf) {
            if (!dependencies.insert(leaf.name).second)
                return;
            if (leaf.transform.is_array())
                for (const auto& piece : leaf.transform)
                    if (piece.is_object() && piece.value("__jx", "") == "transform_self") {
                        const auto name = piece.at("member").get<std::string>();
                        const auto found =
                            std::find_if(instance.structure.fields.begin(), instance.structure.fields.end(),
                                         [&](const Field& f) { return f.name == name; });
                        if (found == instance.structure.fields.end())
                            throw Failure("Unknown transform field '" + name + "'", leaf.source);
                        visit(*found);
                    }
        };
        visit(field);
        return dependencies;
    }
    bool transformCrossesSlots(const Instance& instance, const Field& field) const {
        if (!field.transform.is_array() ||
            std::none_of(field.transform.begin(), field.transform.end(), [](const Json& piece) {
                return piece.is_object() && piece.value("__jx", "") == "transform_self";
            }))
            return false;
        const auto dependencies = transformDependencies(instance, field);
        for (const auto& leaf : instance.structure.fields)
            if (dependencies.contains(leaf.name) && leaf.slot != field.slot)
                return true;
        return false;
    }
    Json generate(const Instance& i, const std::string& path) {
        Json control = {{"type", "collection_panel"},
                        {"collection_name", i.structure.collection},
                        {"size", {0, 0}},
                        {"controls", Json::array()}};
        std::map<uint64_t, Json> readers;
        for (const auto& f : i.structure.fields) {
            if (f.kind == "ItemSlot")
                continue;
            if (!readers.contains(f.slot)) {
                Json reader = {{"type", "panel"},
                               {"size", {0, 0}},
                               {"collection_index", i.start + f.slot},
                               {"property_bag",
                                {{"#jx_color", -16777216},
                                 {"#jx_item", -1},
                                 {"#jx_count_text", ""},
                                 {"#jx_total", 0.0},
                                 {"#jx_current", 0.0},
                                 {"#jx_int_min", -2147483648LL}}},
                               {"bindings", Json::array()}};
                reader["bindings"].push_back(
                    {{"binding_type", "collection_details"}, {"binding_collection_name", f.collection}});
                const std::vector<std::pair<std::string, std::string>> sources{
                    {"#item_custom_color", "#jx_color"},
                    {"#item_id_aux", "#jx_item"},
                    {"#inventory_stack_count", "#jx_count_text"},
                    {"#item_durability_total_amount", "#jx_total"},
                    {"#item_durability_current_amount", "#jx_current"}};
                for (const auto& [source, target] : sources)
                    reader["bindings"].push_back({{"binding_type", "collection"},
                                                  {"binding_collection_name", f.collection},
                                                  {"binding_name", source},
                                                  {"binding_name_override", target},
                                                  {"binding_condition", f.condition}});
                // One integer expression reconstructs RGB24 + count6 + damage2.
                // Durability floats enter only comparisons. Integer string
                // reparsing prevents positive white float variants promoting the sum.
                view(reader,
                     "((1 - (#jx_item = -1) * 1) * ("
                     "(('' + #jx_color) * 1 + 16777216) * (#jx_color < 0) + "
                     "(1 - (#jx_color < 0) * 1) * 16777215 + "
                     "((#jx_count_text - '') * 1 + (#jx_count_text = '') * 1 - 1) * 16777216 + "
                     "(#jx_total - #jx_current > 0) * 1073741824 - "
                     "(#jx_total - #jx_current > 1) * 1073741824 + "
                     "(#jx_total - #jx_current > 2) * 1073741824 + "
                     "(#jx_total - #jx_current > 1) * #jx_int_min))",
                     "#jx_payload");
                readers[f.slot] = reader;
            }
            auto& reader = readers[f.slot];
            const auto firstBinding = reader["bindings"].size();
            // The slot payload is signed int32. Decode unsigned mixed-radix
            // digits without a 2^32 literal or float arithmetic at runtime.
            view(reader, rawFieldExpression(f), "#" + nativeMember(f.name));
            auto readerIndex = static_cast<size_t>(std::distance(readers.begin(), readers.find(f.slot)));
            for (auto binding = firstBinding; binding < reader["bindings"].size(); ++binding)
                c.result.mappings.push_back({path + "/controls/" + std::to_string(readerIndex) + "/" +
                                                 readerName(i, f) + "/bindings/" + std::to_string(binding),
                                             f.source, i.name, f.name});
        }
        for (auto& [slot, reader] : readers)
            control["controls"].push_back({{"__jx_" + i.name + "_slot_" + std::to_string(slot), reader}});
        // Cross-slot transforms need one native source control exposing their raw leaves.
        // These are transport relays; the transform itself remains one consumer expression.
        std::set<std::string> relayed;
        for (const auto& field : i.structure.fields)
            if (field.kind == "radix" && exportedInstances.contains(i.name))
                // Instance parameters read raw leaves from the instance control by name.
                relayed.insert(field.name);
            else if (field.kind == "radix" && transformCrossesSlots(i, field)) {
                const auto dependencies = transformDependencies(i, field);
                relayed.insert(dependencies.begin(), dependencies.end());
            }
        for (const auto& field : i.structure.fields)
            if (relayed.contains(field.name))
                view(control, "#" + nativeMember(field.name), "#" + nativeMember(field.name),
                     readerName(i, field));
        return control;
    }
    std::string parameterRef(const Json& r, Json& consumer, const std::string& requestedTarget) {
        const auto span = getSpan(r.at("source"));
        const auto& structure = module.structures.at(r.at("structure").get<std::string>());
        if (structure.transport == "Binding")
            return frameRef(structure, r, consumer, requestedTarget, r.at("parameter").get<std::string>());
        if (r.contains("info"))
            throw Failure("!" + r.at("info").get<std::string>() + " needs a language 10 packet structure", span);
        const std::string member = r.at("member");
        const auto found = std::find_if(structure.fields.begin(), structure.fields.end(),
                                        [&](const auto& f) { return f.name == member; });
        if (found == structure.fields.end())
            throw Failure("Unknown member '" + member + "'", span);
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, found->source});
        if (found->kind == "ItemSlot" || r.value("present", false))
            throw Failure("Instance parameters expose data fields; ItemSlot identities and .present are "
                          "allocation-specific",
                          span);
        const Instance generic{structure, r.at("instance"), 0, span, {}, {}, {}};
        auto target = requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
        // The site's variable names the instance control, which relays every raw leaf.
        view(consumer,
             fieldTransform(
                 generic, *found, [](const Field& field) { return "#" + nativeMember(field.name); }, consumer),
             target, r.at("parameter").get<std::string>());
        return target;
    }
    std::pair<const Instance*, const Field*> resolveReference(const Json& r) {
        auto span = getSpan(r["source"]);
        if (r.contains("info"))
            throw Failure("!" + r.at("info").get<std::string>() + " needs a language 10 packet structure", span);
        if (r.contains("parameter"))
            throw Failure("Instance parameter fields have no compile-time slot", span);
        if (instances.contains(r.at("instance").get<std::string>()) &&
            instances.at(r.at("instance").get<std::string>()).structure.transport == "Binding")
            throw Failure("Binding transport fields have no collection slot", span);
        const std::string name = r["instance"], member = r["member"];
        if (!instances.contains(name))
            throw Failure("Unknown instance '" + name + "'", span);
        auto& i = instances.at(name);
        auto found = std::find_if(i.structure.fields.begin(), i.structure.fields.end(),
                                  [&](auto& f) { return f.name == member; });
        if (found == i.structure.fields.end())
            throw Failure("Unknown member '" + member + "'", span);
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, i.source});
        return {&i, &*found};
    }

    Json slotMetadata(const Json& value) {
        const auto& r = value.at("reference");
        const Structure* packet = nullptr;
        if (r.contains("parameter"))
            packet = &module.structures.at(r.at("structure").get<std::string>());
        else if (instances.contains(r.at("instance").get<std::string>()))
            packet = &instances.at(r.at("instance").get<std::string>()).structure;
        if (packet && packet->packet) {
            const std::string member = r.at("member");
            for (const auto& field : packet->fields)
                if (field.name == member && arrayField(field)) {
                    if (value.at("__jx") != "collectionof")
                        throw Failure("A ResizableArray has a collection name, not a slot index",
                                      getSpan(r.at("source")));
                    return rowCollection(*packet, field);
                }
        }
        const auto [instance, field] = resolveReference(value.at("reference"));
        if (value.at("__jx") == "indexof")
            return instance->start + field->slot;
        return field->collection;
    }

    // Computes a runtime index into its own property, inside `before` and `after`.
    void indexProperty(const Json& r, Json& consumer, const std::string& indexTarget,
                       const std::string& before = {}, const std::string& after = {}) {
        std::string indexExpression = before + "(";
        bool definitionTime = true;
        for (const auto& part : r.at("index")) {
            std::string token;
            if (part.is_object()) {
                const auto kind = part.value("__jx", "");
                if (kind == "indexof" || kind == "collectionof")
                    token = slotMetadata(part).dump();
                else if (kind == "static")
                    token = std::to_string(allocation(part.at("value")));
                else {
                    definitionTime &= part.value("local", "") == "variable";
                    token = ref(part, consumer);
                }
            } else {
                token = part.get<std::string>();
                const auto literal = Json::parse(token, nullptr, false);
                if (literal.is_number_float() || literal.is_string()) {
                    token = "#jx_literal_" + std::to_string(bindingId++);
                    consumer["property_bag"][token] = literal;
                    definitionTime = false;
                }
            }
            indexExpression += token + " ";
        }
        indexExpression = nativeExpression(indexExpression + ")" + after);
        if (definitionTime) {
            const auto variable = "$" + indexTarget.substr(1);
            consumer[variable] = indexExpression;
            consumer["property_bag"][indexTarget] = variable;
        } else
            view(consumer, indexExpression, indexTarget);
    }
    std::string lookupRef(const Json& r, Json& consumer, const std::string& requestedTarget) {
        const auto& table = r.at("lookup");
        const auto id = std::to_string(bindingId++);
        const auto data = "#jx_table_" + id, at = "#jx_at_" + id;
        const auto width = std::to_string(table.at("width").get<size_t>());
        const auto target = requestedTarget.empty() ? "#jx_ref_" + id : requestedTarget;
        const std::string kind = table.at("kind"), pad = table.at("pad");
        const auto minimum = table.at("minimum").get<int64_t>();
        consumer["property_bag"][data] = table.at("data");
        consumer["property_bag"][at] = 1;
        indexProperty(r, consumer, at, "(((", " + 1) * " + width + ") + 1)");
        // A slice only survives as a binding of its own: padding and offsets come off in a second one.
        const bool direct = target != "#visible" && target != "#enabled" && pad.empty() && !minimum && kind != "boolean";
        const auto row = direct ? target : "#jx_row_" + id;
        if (!direct)
            consumer["property_bag"][row] = kind == "string" ? Json("") : Json(0);
        rawBinding(consumer, "((('%.' + (" + at + " + " + width + ") + 's') * " + data + ") - (('%.' + (" + at +
                                 " + 0) + 's') * " + data + ")" + (kind == "string" ? ")" : " + 0)"), row);
        if (direct)
            return target;
        if (kind == "string")
            rawBinding(consumer, "(" + row + " - '" + pad + "')", target);
        else
            view(consumer, "(" + row + (kind == "boolean" ? " = 1)" : " - " + std::to_string(-minimum) + ")"), target);
        return target;
    }
    std::string indexedRef(const Json& r, Json& consumer, const std::string& requestedTarget) {
        const auto span = getSpan(r.at("source"));
        const std::string name = r.at("instance");
        if (!module.instanceArrays.contains(name))
            throw Failure("Unknown instance array '" + name + "'", span);
        if (r.contains("info"))
            throw Failure("!" + r.at("info").get<std::string>() + " needs a language 10 packet structure", span);
        const auto& array = module.instanceArrays.at(name);
        const auto& structure = module.structures.at(array.type);
        const std::string member = r.at("member");
        const auto field = std::find_if(structure.fields.begin(), structure.fields.end(),
                                        [&](const auto& f) { return f.name == member; });
        if (field == structure.fields.end())
            throw Failure("Unknown member '" + member + "'", span);
        if (field->kind == "ItemSlot")
            throw Failure(
                "Runtime array indices require a numeric field; ItemSlot identities are compile-time", span);
        c.result.references.push_back(
            {r.contains("member_source") ? getSpan(r.at("member_source")) : span, array.source});

        const auto constantIndex = IntegerExpression(r.at("index"), span).lower(true, true);
        const auto inRange = [&](int64_t index) {
            return !r.contains("range") ||
                   (index >= r["range"][0].get<int64_t>() && index < r["range"][1].get<int64_t>());
        };
        if (constantIndex.is_number_integer() ||
            std::none_of(array.members.begin(), array.members.end(),
                         [&](const auto& element) { return inRange(element.first); })) {
            const auto index = constantIndex.is_number_integer() ? constantIndex.get<int64_t>() : -1;
            const auto found =
                std::find_if(array.members.begin(), array.members.end(),
                             [&](const auto& element) { return inRange(index) && element.first == index; });
            if (found != array.members.end()) {
                auto element = r;
                element.erase("index");
                element["instance"] = found->second;
                return ref(element, consumer, requestedTarget);
            }
            const auto target =
                requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
            consumer["property_bag"][target] = 0;
            return target;
        }

        const auto indexTarget = "#jx_index_" + std::to_string(bindingId++);
        indexProperty(r, consumer, indexTarget);

        // Readers remain statically allocated. Missing/sparse/negative indices
        // match no branch and return zero instead of clamping to a record.
        std::string sum = "(0";
        for (const auto& [index, instance] : array.members) {
            if (!inRange(index))
                continue;
            auto element = r;
            element.erase("index");
            element["instance"] = instance;
            const auto value = ref(element, consumer);
            const auto branch = "#jx_choice_" + std::to_string(bindingId++);
            view(consumer, "(" + value + " * (" + indexTarget + " = " + std::to_string(index) + "))", branch);
            sum += " + " + branch;
        }
        const auto target =
            requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
        view(consumer, sum + ")", target);
        return target;
    }

    bool declaresProperty(const Json& control, const std::string& token) const {
        if (!control.is_object())
            return false;
        if (control.contains("property_bag") && control["property_bag"].contains(token))
            return true;
        if (control.contains("bindings") && control["bindings"].is_array())
            for (const auto& binding : control["bindings"])
                if (binding.is_object() && binding.value("target_property_name", "") == token)
                    return true;
        // Follow same-module inheritance; external definitions can use an explicit source name.
        return false;
    }

    bool declaresAt(const std::string& pointer, const std::string& key, const std::string& token,
                    std::set<std::string>& visited) const {
        if (!visited.insert(pointer).second)
            return false;
        const auto& control = module.document.at(Json::json_pointer(pointer));
        if (declaresProperty(control, token))
            return true;
        const auto at = key.find('@');
        if (at == std::string::npos)
            return false;
        auto base = key.substr(at + 1);
        const auto dot = base.find('.');
        if (dot != std::string::npos) {
            if (base.substr(0, dot) != module.document.value("namespace", ""))
                return false;
            base = base.substr(dot + 1);
        }
        for (auto it = module.document.begin(); it != module.document.end(); ++it)
            if (it.key().substr(0, it.key().find('@')) == base)
                return declaresAt("/" + pointerKey(it.key()), it.key(), token, visited);
        return false;
    }

    std::string scopedSource(const Json& reference, const std::string& token) const {
        if (reference.contains("control")) {
            const std::string name = reference.at("control");
            // Explicit dynamic names cannot be resolved statically; native lookup still can.
            if (name.starts_with('$'))
                return {};
            for (const auto& [pointer, span] : module.declarations) {
                if (!module.document.contains(Json::json_pointer(pointer)))
                    continue;
                const auto& value = module.document.at(Json::json_pointer(pointer));
                auto native = controlPath(pointer);
                if (value.is_object() && native.substr(native.rfind('/') + 1) == name)
                    return pointer;
            }
            return {};
        }
        const auto scope = reference.at("context").get<std::string>();
        auto path = currentPath;
        const auto parent = path.rfind("/controls/");
        if (scope == "ancestor") {
            while (true) {
                const auto at = path.rfind("/controls/");
                if (at == std::string::npos)
                    break;
                path.resize(at);
                std::set<std::string> visited;
                const auto key = Json::json_pointer(path).back();
                if (declaresAt(path, key, token, visited)) {
                    auto name = controlPath(path);
                    return path;
                }
            }
        } else if (parent != std::string::npos) {
            const auto controls = path.substr(0, parent) + "/controls";
            const auto& siblings = module.document.at(Json::json_pointer(controls));
            std::vector<std::string> candidates;
            for (size_t i = 0; i < siblings.size(); ++i) {
                if (!siblings[i].is_object())
                    continue;
                for (auto it = siblings[i].begin(); it != siblings[i].end(); ++it) {
                    const auto pointer = controls + "/" + std::to_string(i) + "/" + pointerKey(it.key());
                    if (pointer == currentPath)
                        continue;
                    std::set<std::string> visited;
                    if (declaresAt(pointer, it.key(), token, visited))
                        candidates.push_back(pointer);
                }
            }
            if (candidates.size() == 1)
                return candidates.front();
            if (candidates.size() > 1)
                throw Failure("Ambiguous sibling property " + token + "; specify sibling(\"control_name\")",
                              getSpan(reference.at("source")));
        }
        throw Failure("No authored " + scope + " declares " + token + "; specify " + scope +
                          "(\"control_name\") for a source outside this definition",
                      getSpan(reference.at("source")));
    }

    const SourceSpan* localDeclaration(const std::string& owner, const std::string& token,
                                       std::set<std::string>& visited) const {
        if (owner.empty() || !visited.insert(owner).second)
            return nullptr;
        const auto declaration =
            owner + (token.starts_with('#') ? "/property_bag/" : "/") + pointerKey(token);
        if (module.declarations.contains(declaration))
            return &module.declarations.at(declaration);
        if (token.starts_with('$') && module.declarations.contains(declaration + "|default"))
            return &module.declarations.at(declaration + "|default");
        const auto& body = module.document.at(Json::json_pointer(owner));
        if (body.contains("bindings") && body["bindings"].is_array())
            for (size_t i = 0; i < body["bindings"].size(); ++i) {
                const auto& binding = body["bindings"][i];
                const auto pointer = owner + "/bindings/" + std::to_string(i) + "/target_property_name";
                if (binding.is_object() && binding.value("target_property_name", "") == token &&
                    module.declarations.contains(pointer))
                    return &module.declarations.at(pointer);
            }
        const auto key = Json::json_pointer(owner).back();
        const auto at = key.find('@');
        if (at == std::string::npos)
            return nullptr;
        auto base = key.substr(at + 1);
        const auto dot = base.find('.');
        if (dot != std::string::npos) {
            if (base.substr(0, dot) != module.document.value("namespace", ""))
                return nullptr;
            base = base.substr(dot + 1);
        }
        for (auto it = module.document.begin(); it != module.document.end(); ++it)
            if (it.key().substr(0, it.key().find('@')) == base)
                return localDeclaration("/" + pointerKey(it.key()), token, visited);
        return nullptr;
    }

    void localNavigation(const Json& reference, const std::string& path, const std::string& token) {
        if (path.empty())
            return;
        if (reference.contains("context_source") && module.declarations.contains(path))
            c.result.references.push_back(
                {getSpan(reference.at("context_source")), module.declarations.at(path)});
        auto owner = path;
        std::set<std::string> visited;
        while (!owner.empty()) {
            if (const auto* declaration = localDeclaration(owner, token, visited)) {
                c.result.references.push_back({getSpan(reference.at("member_source")), *declaration});
                return;
            }
            // Construction-time variables inherit through parents; properties do not.
            const auto parent = owner.rfind("/controls/");
            if (token.starts_with('$') && reference.value("context", "this") == "this" &&
                parent != std::string::npos)
                owner.resize(parent);
            else
                break;
        }
    }

    std::string ref(const Json& r, Json& consumer, const std::string& requestedTarget = {}) {
        if (r.contains("local")) {
            const auto token =
                std::string(r.at("local") == "property" ? "#" : "$") + r.at("member").get<std::string>();
            const auto context = r.value("context", "this");
            if (context != "this") {
                auto target =
                    requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
                const auto sourcePath = scopedSource(r, token);
                auto source =
                    r.contains("control") ? r.at("control").get<std::string>() : controlPath(sourcePath);
                if (!r.contains("control"))
                    source = source.substr(source.rfind('/') + 1);
                localNavigation(r, sourcePath, token);
                view(consumer, token, target, source);
                consumer["bindings"].back()["resolve_" + context + "_scope"] = true;
                return target;
            }
            localNavigation(r, currentPath, token);
            if (!requestedTarget.empty() && r.at("local") == "property" && requestedTarget != token) {
                view(consumer, token, requestedTarget);
                return requestedTarget;
            }
            return token;
        }
        if (r.contains("lookup"))
            return lookupRef(r, consumer, requestedTarget);
        if (r.contains("parameter"))
            return parameterRef(r, consumer, requestedTarget);
        if (r.contains("index"))
            return indexedRef(r, consumer, requestedTarget);
        if (const auto bound = instances.find(r.at("instance").get<std::string>());
            bound != instances.end() && bound->second.structure.transport == "Binding") {
            const auto& i = bound->second;
            if (!i.structure.packet)
                return frameRef(i.structure, r, consumer, requestedTarget, i.name);
            if (!currentPath.starts_with(i.declaration + "/controls/"))
                throw Failure("!ref(" + i.name + ".…) must sit under the control that declares its !use",
                              getSpan(r.at("source")));
            return frameRef(i.structure, r, consumer, requestedTarget, i.owner);
        }
        const auto [instance, found] = resolveReference(r);
        const auto& i = *instance;
        const auto span = getSpan(r["source"]);
        if (!i.group.empty()) {
            const bool presence = r.value("present", false);
            if (found->kind == "ItemSlot" && !presence)
                return std::to_string(i.start + found->slot);
            if (presence)
                throw Failure(
                    "Packed metadata presence is shared; compare the decoded value to its default instead",
                    span);
            auto target =
                requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
            view(consumer,
                 fieldTransform(
                     i, *found, [&](const Field& field) { return exposed(i, field, presence); }, consumer),
                 target, i.owner);
            consumer["bindings"].back()["resolve_ancestor_scope"] = true;
            bindingSourceOwners[{currentPath, target}] = groupOwnerPointers.at(i.group);
            return target;
        }
        if (found->kind == "ItemSlot")
            return std::to_string(i.start + found->slot);
        if (r.value("present", false)) {
            auto target =
                requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
            view(consumer, "(not (#jx_item = -1))", target, readerName(i, *found));
            return target;
        }
        auto target = requestedTarget.empty() ? "#jx_ref_" + std::to_string(bindingId++) : requestedTarget;
        view(consumer,
             fieldTransform(
                 i, *found, [](const Field& field) { return "#" + nativeMember(field.name); }, consumer),
             target, transformCrossesSlots(i, *found) ? i.name : readerName(i, *found));
        return target;
    }
    void lowerValue(Json& v, Json& added, const std::string& path, const std::string& property = {},
                    bool staticLayout = false) {
        if (v.is_array()) {
            const bool geometry = property == "size" || property == "min_size" || property == "max_size" ||
                                  property == "offset" || property == "grid_position" ||
                                  property == "grid_dimensions";
            for (size_t i = 0; i < v.size(); ++i)
                lowerValue(v[i], added, path + "/" + std::to_string(i), {}, staticLayout || geometry);
            return;
        }
        const auto directive = module.directives.contains(path);
        if (directive && v.is_object() && v.value("__jx", "") == "static") {
            v = allocation(v.at("value"));
        } else if (directive && v.is_object() &&
                   (v.value("__jx", "") == "indexof" || v.value("__jx", "") == "collectionof")) {
            v = slotMetadata(v);
        } else if (directive && v.is_object() && v.value("__jx", "") == "ref") {
            auto target = property.empty() ? "#jx_value_" + std::to_string(bindingId++) : "#" + property;
            auto expression = ref(v, added, target);
            if (expression.starts_with('$')) {
                v = expression;
                return;
            }
            if (!expression.starts_with('#')) {
                if (v.value("present", false))
                    throw Failure("ItemSlot has no data presence reader", getSpan(v["source"]));
                v = std::stoll(expression);
                return;
            }
            // The source view writes directly to the consumer property; avoid
            // an extra alias callback on every direct !ref.
            v = target;
        } else if (directive && v.is_object() && v.value("__jx", "") == "expr") {
            for (auto& part : v["pieces"]) {
                if (part.is_object() &&
                    (part.value("__jx", "") == "indexof" || part.value("__jx", "") == "collectionof"))
                    part = slotMetadata(part).dump();
            }
            for (auto& part : v["pieces"])
                if (part.is_object() && part.value("__jx", "") == "static")
                    part = std::to_string(allocation(part.at("value")));
            const auto optimized = IntegerExpression(v["pieces"], getSpan(v["source"]))
                                       .lower(module.optimization.fold,
                                              module.optimization.constexprExpressions || staticLayout);
            if (optimized.is_number_integer()) {
                v = optimized;
                return;
            }
            // A layout axis cannot read the text of an expression with decimals.
            if (module.languageVersion >= 11 && (module.optimization.constexprExpressions || staticLayout))
                if (const auto number = constantResult(optimized, getSpan(v["source"]))) {
                    v = *number;
                    return;
                }
            v["pieces"] = optimized;
            // Definition-time expressions do not need a view binding. In
            // particular, size/grid coordinates cannot consume a #property,
            // and a constant-only view has no property notification source.
            // Keep the native expression when constexpr is disabled rather
            // than replacing it with an unusable runtime binding.
            bool definitionTime = true;
            for (const auto& part : v["pieces"])
                if (part.is_object() &&
                    !(part.value("__jx", "") == "ref" && part.value("local", "") == "variable"))
                    definitionTime = false;
            if (definitionTime) {
                std::string expression = "(";
                NativeExpressionTypes types;
                for (const auto& part : v["pieces"]) {
                    auto token = part.is_object() ? ref(part, added) : part.get<std::string>();
                    if (!part.is_object()) {
                        const auto literal = Json::parse(token, nullptr, false);
                        if (literal.is_number_float() || literal.is_string()) {
                            // Native inline fractional literals may be parsed
                            // as integers. Typed JSON variables retain floats
                            // and strings during definition-time evaluation.
                            token = "$jx_literal_" + std::to_string(bindingId++);
                            added[token] = literal;
                            types[token] = nativeType(literal);
                        }
                    }
                    expression += token + " ";
                }
                v = nativeExpression(expression + ")", types);
                return;
            }
            std::string expression = "(";
            NativeExpressionTypes types;
            for (auto& part : v["pieces"]) {
                auto token = part.is_object() ? (part.value("__jx", "") == "static"
                                                     ? std::to_string(allocation(part.at("value")))
                                                     : ref(part, added))
                                              : part.get<std::string>();
                if (!part.is_object()) {
                    auto number = Json::parse(token, nullptr, false);
                    if (number.is_number_float() || number.is_string()) {
                        token = "#jx_literal_" + std::to_string(bindingId++);
                        added["property_bag"][token] = number;
                        types[token] = nativeType(number);
                    }
                }
                expression += token + " ";
            }
            expression += ")";
            auto target = property.empty() ? "#jx_value_" + std::to_string(bindingId++) : "#" + property;
            view(added, expression, target, {}, types);
            v = target;
        } else
            lower(v, path);
    }
    void lower(Json& node, const std::string& path) {
        if (node.is_array()) {
            for (size_t i = 0; i < node.size(); ++i)
                lower(node[i], path + "/" + std::to_string(i));
            return;
        }
        if (!node.is_object())
            return;
        // Only definition/control bodies own runtime bindings; nested bag and binding objects do not.
        const auto previousPath = currentPath;
        const auto controlAt = path.rfind("/controls/");
        if (path.find('/', 1) == std::string::npos ||
            (controlAt != std::string::npos && path.find('/', controlAt + 10) != std::string::npos &&
             path.find('/', path.find('/', controlAt + 10) + 1) == std::string::npos))
            currentPath = path;
        Json added = Json::object();
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key() == "property_bag" && it.value().is_object()) {
                for (auto bag = it.value().begin(); bag != it.value().end(); ++bag) {
                    auto bagPath = path + "/property_bag/" + pointerKey(bag.key());
                    if (module.directives.contains(bagPath)) {
                        lowerValue(bag.value(), added, bagPath,
                                   bag.key().starts_with('#') ? bag.key().substr(1) : bag.key());
                        if (bag.value().is_string() && bag.value().get<std::string>().starts_with('#'))
                            bag.value() = 0;
                    }
                }
            } else
                lowerValue(it.value(), added, path + "/" + pointerKey(it.key()),
                           it.key().starts_with('#') ? "" : it.key());
        }
        if (const auto shared = packetDecoders.find(path); shared != packetDecoders.end()) {
            auto& decoders = shared->second;
            if (added.contains("bindings"))
                for (const auto& binding : added["bindings"])
                    decoders["bindings"].push_back(binding);
            if (added.contains("property_bag"))
                decoders["property_bag"].update(added["property_bag"]);
            added.update(decoders);
        }
        if (added.contains("bindings")) {
            if (!node.contains("bindings"))
                node["bindings"] = Json::array();
            if (!node["bindings"].is_array())
                throw Failure("bindings must be an array", {});
            for (auto& binding : added["bindings"]) {
                const bool verbatim = binding.value("__jx_verbatim", false);
                binding.erase("__jx_verbatim");
                node["bindings"].push_back(binding);
                if (!verbatim)
                    generatedBindings[path].insert(binding.at("target_property_name").get<std::string>());
            }
        }
        if (added.contains("property_bag")) {
            if (!node.contains("property_bag"))
                node["property_bag"] = Json::object();
            for (auto it = added["property_bag"].begin(); it != added["property_bag"].end(); ++it)
                node["property_bag"][it.key()] = it.value();
        }
        for (auto it = added.begin(); it != added.end(); ++it)
            if (it.key().starts_with('$'))
                node[it.key()] = it.value();
        for (const auto& binding : added.value("bindings", Json::array())) {
            const auto name = binding.value("target_property_name", "");
            if (name.starts_with("#jx_"))
                ownedNames.insert(name);
        }
        if (added.contains("property_bag"))
            for (auto it = added["property_bag"].begin(); it != added["property_bag"].end(); ++it)
                if (it.key().starts_with("#jx_"))
                    ownedNames.insert(it.key());
        for (auto it = added.begin(); it != added.end(); ++it)
            if (it.key().starts_with("$jx_"))
                ownedNames.insert(it.key());
        currentPath = previousPath;
    }
    void assertions() {
        if (module.assertions.empty())
            return;
        instances = groupedInstances;
        for (const auto& [name, declared] : allocatedInstances) {
            if (declared.size() == 1 && !instances.contains(name))
                instances.emplace(name, declared.front());
            else
                ambiguousInstances.insert(name);
        }
        for (const auto& assertion : module.assertions) {
            const auto source = getSpan(assertion.at("source"));
            const auto result = Condition(assertion.at("condition"), source, [&](const Json& piece) -> Condition::Value {
                if (piece.value("__jx", "") == "static")
                    return allocation(piece.at("value"));
                if (piece.value("__jx", "") == "validate") {
                    const auto failures = validateFrame(module.structures.at(piece.at("structure").get<std::string>()));
                    if (failures.empty())
                        return 1;
                    std::string list;
                    for (const auto& failure : failures)
                        list += (list.empty() ? "" : "; ") + failure;
                    throw Failure("!validate(" + piece.at("structure").get<std::string>() + ") failed: " + list,
                                  getSpan(piece.at("source")));
                }
                throw Failure("!compiler_assert takes compile-time integers, booleans, !sizeof and !offsetof", source);
            }).evaluate();
            if (!result || !*result) {
                const auto message = assertion.value("message", "");
                throw Failure("Compiler assertion failed: " +
                                  (message.empty() ? assertion.value("text", "") : message),
                              source);
            }
        }
    }
    void bindInstanceArguments(const std::string& root) {
        for (const auto& [site, entries] : module.instanceArguments) {
            if (site != root && !site.starts_with(root + "/"))
                continue;
            auto& node = module.document.at(Json::json_pointer(site));
            for (const auto& entry : entries) {
                const auto span = getSpan(entry.at("source"));
                const std::string variable = entry.at("variable");
                if (entry.contains("forward")) {
                    const std::string forwarded = entry.at("forward");
                    // Descendants inherit the variable; a self-assignment would only shadow it.
                    if (forwarded != variable)
                        node[variable] = forwarded;
                    continue;
                }
                const std::string name = entry.at("instance");
                if (groupedInstances.contains(name))
                    throw Failure("Pack group instance '" + name + "' cannot be an Instance argument", span);
                if (!instances.contains(name))
                    throw Failure("Unknown instance '" + name + "'", span);
                const auto& instance = instances.at(name);
                c.result.references.push_back({span, instance.source});
                const auto expected = getSpan(entry.at("structure_source"));
                const auto& actual = instance.structure.source;
                if (actual.file != expected.file || actual.begin != expected.begin || actual.end != expected.end)
                    throw Failure("Instance argument requires Instance<" + entry.at("structure").get<std::string>() +
                                      ">, received " + instance.structure.name + " instance '" + name + "'",
                                  span);
                if (instance.declaration.empty() || !site.starts_with(instance.declaration + "/controls/"))
                    throw Failure("Instance '" + name + "' must be declared by an ancestor of this control", span);
                // Packet consumers read the decoded values from the control that declares the !use.
                node[variable] = instance.structure.packet ? instance.owner : name;
            }
        }
    }
    void run() {
        c.result.layout = {
            {"schema_version", 3}, {"structures", Json::object()}, {"instances", Json::object()}};
        c.result.layout["constants"] = Json::object();
        for (auto& [name, constant] : module.constants)
            c.result.layout["constants"][name] = constant.value;
        for (auto& [name, s] : module.structures) {
            Json fields = Json::object();
            for (auto& f : s.fields) {
                fields[f.name] = {{"kind", f.kind},
                                  {"slot_offset", f.slot},
                                  {"min", f.min},
                                  {"max", f.max},
                                  {"radix", f.radix},
                                  {"multiplier", f.multiplier},
                                  {"collection_name", f.collection},
                                  {"scope", f.scope},
                                  {"condition", f.condition}};
                if (f.enumInfo.is_object())
                    fields[f.name]["enum"] = f.enumInfo;
                if (f.transform.is_array())
                    fields[f.name]["transform"] = f.transform;
            }
            if (s.transport == "Binding") {
                c.result.layout["structures"][name] = {{"transport", "Binding"}, {s.packet ? "packet" : "frame", s.frame}};
                continue;
            }
            c.result.layout["structures"][name] = {{"slot_count", s.slots},
                                                   {"packing", s.aggressive ? "aggressive" : "sequential"},
                                                   {"fields", fields}};
            if (!s.arrays.empty())
                c.result.layout["structures"][name]["arrays"] = s.arrays;
            if (!s.nestedTypes.empty()) {
                auto& nested = c.result.layout["structures"][name]["nested_structures"];
                nested = Json::object();
                for (const auto& [path, info] : s.nestedTypes)
                    nested[path] = info.first;
            }
        }
        // Groups have document-wide logical names so consumers in reusable
        // definitions can target the owning ancestor in the instantiated tree.
        collectGroups(module.document, "");
        for (const auto& [path, relay] : parentRelays) {
            auto& parent = module.document[Json::json_pointer(path)];
            if (!parent.contains("bindings"))
                parent["bindings"] = Json::array();
            if (!parent["bindings"].is_array())
                throw Failure("Pack group owner bindings must be an array", {});
            if (relay.contains("bindings"))
                for (const auto& binding : relay["bindings"])
                    parent["bindings"].push_back(binding);
            if (!parent.contains("property_bag"))
                parent["property_bag"] = Json::object();
            if (relay.contains("property_bag"))
                parent["property_bag"].update(relay["property_bag"]);
        }
        const auto groupNext = next;
        const auto groupAllocated = allocated;
        for (auto it = module.document.begin(); it != module.document.end(); ++it) {
            if (!it.value().is_object())
                continue;
            definition = it.key();
            instances = groupedInstances;
            next = groupNext;
            allocated = groupAllocated;
            const auto root = "/" + pointerKey(it.key());
            exportedInstances.clear();
            for (const auto& [site, entries] : module.instanceArguments)
                if (site == root || site.starts_with(root + "/"))
                    for (const auto& entry : entries)
                        if (entry.contains("instance"))
                            exportedInstances.insert(entry.at("instance").get<std::string>());
            packetOwners.clear();
            collect(it.value(), root);
            relayPackets();
            for (const auto& [name, instance] : instances)
                if (!groupedInstances.contains(name))
                    allocatedInstances[name].push_back(instance);
            bindInstanceArguments(root);
            planPacketReads(root);
            lower(it.value(), root);
        }
        staticRowGates();
        assertions();
        if (module.optimization.bindings) {
            if (c.options.onStage)
                c.options.onStage("Analyze and simplify generated expressions");
            optimizeGeneratedExpressions(c, module.document, generatedBindings, rawExpressionTypes,
                                         bindingSourceOwners);
        }
        if (module.optimization.bindings) {
            if (c.options.onStage)
                c.options.onStage("Optimize bindings: CSE, fusion and hoisting");
            const auto created = optimizeBindings(module.document, generatedBindings, bindingSourceOwners, c.options);
            ownedNames.insert(created.begin(), created.end());
            if (c.options.onStage)
                c.options.onStage("Simplify expressions after binding optimization");
            optimizeGeneratedExpressions(c, module.document, generatedBindings, rawExpressionTypes,
                                         bindingSourceOwners);
        }
        if (module.optimization.payloads) {
            if (c.options.onStage)
                c.options.onStage("Optimize payload transport: relay whole slots");
            optimizePayloadTransport(c, module, payloadGroups);
        }
        if (module.optimization.decoders) {
            if (c.options.onStage)
                c.options.onStage("Share decoder subexpressions");
            optimizeDecoderExpressions(c, module, payloadGroups);
        }
        if (module.optimization.relays) {
            if (c.options.onStage)
                c.options.onStage("Collapse payload relay hops");
            collapsePayloadRelays(c, module, payloadGroups);
        }
        if (module.optimization.placement) {
            if (c.options.onStage)
                c.options.onStage("Place decoders near consumers");
            placeDecoders(c, module, payloadGroups);
        }
        if (module.optimization.trees) {
            if (c.options.onStage)
                c.options.onStage("Optimize control trees: anti-unification");
            auto treeNames = ownedNames;
            treeNames.insert(module.privateProperties.begin(), module.privateProperties.end());
            deduplicateControlTrees(c, module, treeNames, payloadGroups);
        }
        if (module.optimization.names) {
            if (c.options.onStage)
                c.options.onStage("Compact internal binding names");
            compactBindingNames(c, module);
        }
        if (c.options.onStage)
            c.options.onStage("Finalize document and layout");
        c.result.document = module.document;
        fingerprint(c.result.layout);
    }
};
void lower(Context& context, Module& module) {
    Lowerer(context, module).run();
}
} // namespace jsonuic::detail
