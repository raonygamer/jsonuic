#include "Internal.hpp"
#include <algorithm>
#include <regex>
#include <set>

namespace jsonuic::detail {
void pack(Structure& s) {
    constexpr auto capacity = SlotCapacity;
    std::set<std::string> nativeNames;
    for (auto& f : s.fields) {
        if (!nativeNames.insert(nativeMember(f.name)).second)
            throw Failure("Ambiguous generated member property", f.source);
        if (f.collection.empty() && s.explicitCollection) f.explicitCollection = true;
        if (f.kind == "radix" && f.scope != "collection")
            throw Failure("The 32-bit slot bus requires collection scope", f.source);
    }
    for (const auto& f : s.fields)
        if (textField(f))
            throw Failure("Text fields need !transport(Binding, ...); the item-slot bus carries numbers",
                          f.source);
    for (const auto& f : s.fields)
        if (f.kind == "radix" && f.radix > capacity)
            throw Failure("Field exceeds the 32-bit slot capacity", f.source);
    struct Group {
        uint64_t product;
        std::string collection, scope, condition;
    };
    std::vector<Group> groups;
    int current = -1;
    std::vector<size_t> order;
    for (size_t i = 0; i < s.fields.size(); ++i)
        if (!s.aggressive || s.fields[i].kind == "radix")
            order.push_back(i);
    if (s.aggressive)
        for (size_t i = 0; i < s.fields.size(); ++i)
            if (s.fields[i].kind == "ItemSlot")
                order.push_back(i);
    for (auto i : order) {
        auto& f = s.fields[i];
        if (f.collection.empty())
            f.collection = s.collection;
        int chosen = -1;
        auto fits = [&](size_t g) {
            auto& group = groups[g];
            return group.product > 0 && group.collection == f.collection && group.scope == f.scope &&
                   group.condition == f.condition && group.product <= capacity / f.radix;
        };
        if (f.kind == "radix") {
            if (s.aggressive) {
                for (size_t g = 0; g < groups.size(); ++g)
                    if (fits(g)) {
                        chosen = static_cast<int>(g);
                        break;
                    }
            } else if (current >= 0 && fits(static_cast<size_t>(current)))
                chosen = current;
        }
        if (chosen < 0) {
            chosen = static_cast<int>(groups.size());
            groups.push_back({f.kind == "radix" ? 1u : 0u, f.collection, f.scope, f.condition});
        }
        f.slot = static_cast<uint64_t>(chosen);
        f.multiplier = groups[chosen].product;
        if (f.kind == "radix")
            groups[chosen].product *= f.radix;
        current = f.kind == "radix" ? chosen : -1;
    }
    s.slots = groups.size();
}
uint64_t decimalDigits(uint64_t value) {
    uint64_t digits = 1;
    for (; value >= 10; value /= 10)
        ++digits;
    return digits;
}
namespace {
// "jsonuictv1:" + five hash digits + ":".
constexpr uint64_t HeaderSize = 17;
std::string section(const std::string& name) {
    return name.substr(0, name.find_first_of(".["));
}
} // namespace
void frameLayout(Structure& s) {
    std::set<std::string> nativeNames;
    for (const auto& f : s.fields)
        if (!nativeNames.insert(nativeMember(f.name)).second)
            throw Failure("Ambiguous generated member property", f.source);
    Json sections = Json::array(), fields = Json::object(), heap = Json::array();
    uint64_t offset = HeaderSize, start = 0;
    int64_t entries = 0;
    std::string current;
    bool open = false;
    const auto close = [&] {
        if (!open)
            return;
        auto& last = sections.back();
        last["end"] = offset + 1; // ']' closes the section.
        last["width"] = offset + 1 - start;
        offset += 1;
    };
    for (auto& f : s.fields) {
        const auto name = section(f.name);
        if (!open || name != current) {
            close();
            current = name;
            open = true;
            start = offset;
            sections.push_back({{"name", name}, {"offset", start}, {"presence_offset", start + 1}});
            offset += 2; // '[' and the presence digit.
        }
        f.section = name;
        f.offset = f.kind == "heap" ? 0 : offset;
        f.width = f.kind == "radix" ? decimalDigits(f.radix - 1) : f.kind == "string" ? 3 + uint64_t(f.max) : 0;
        f.slot = 0;
        f.multiplier = 1;
        Json field = {{"kind", f.kind}, {"section", name}};
        if (f.kind == "heap") {
            f.heap = entries++;
            field["heap_index"] = f.heap;
            field["max_bytes"] = f.max < 0 ? Json(nullptr) : Json(f.max);
            heap.push_back(f.name);
        } else {
            field["offset"] = f.offset;
            field["relative_offset"] = f.offset - start;
            field["width"] = f.width;
        }
        if (f.kind == "string")
            field["bytes"] = f.max;
        if (f.kind == "radix") {
            field.update({{"min", f.min}, {"max", f.max}, {"radix", f.radix}});
            if (f.enumInfo.is_object())
                field["enum"] = f.enumInfo;
            if (f.transform.is_array())
                field["transform"] = f.transform;
        } else if (f.kind == "ItemSlot")
            throw Failure("ItemSlot fields cannot travel in a Binding transport", f.source);
        offset += f.width;
        fields[f.name] = std::move(field);
    }
    close();
    const auto budget = offset < FrameCeiling ? FrameCeiling - offset : 0;
    Json frame = {{"version", FrameVersion},
                  {"binding", s.binding},
                  {"ceiling", FrameCeiling},
                  {"fixed_size", offset},
                  {"heap_start", offset},
                  {"heap_length_width", decimalDigits(budget)},
                  {"text_lead", "\xC2\xA7r"}, // UTF-8 "§r", independent of the execution charset.
                  {"sections", sections},
                  {"fields", fields},
                  {"heap", heap}};
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char byte : frame.dump()) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    auto digits = std::to_string(hash % 100000);
    digits.insert(0, 5 - digits.size(), '0');
    frame["layout_hash"] = digits;
    frame["header"] = "jsonuictv" + std::to_string(FrameVersion) + ":" + digits + ":";
    if (frame["header"].get<std::string>().size() != HeaderSize)
        throw Failure("Frame header size changed", s.source);
    s.frame = std::move(frame);
    s.slots = offset;
}
std::vector<std::string> validateFrame(const Structure& s) {
    std::vector<std::string> failures;
    if (s.transport != "Binding" || !s.frame.is_object())
        return {s.name + " is not a Binding transport"};
    const auto& frame = s.frame;
    const auto fixed = frame.at("fixed_size").get<uint64_t>();
    const auto ceiling = frame.at("ceiling").get<uint64_t>();
    const auto width = frame.at("heap_length_width").get<uint64_t>();
    const auto entries = frame.at("heap").size();
    if (fixed > ceiling || (entries && fixed >= ceiling))
        failures.push_back("fixed size " + std::to_string(fixed) + " leaves no room under the " +
                           std::to_string(ceiling) + "-byte ceiling");
    const auto budget = fixed < ceiling ? ceiling - fixed : 0;
    if (entries && width < decimalDigits(budget))
        failures.push_back("heap length width " + std::to_string(width) + " cannot count the " +
                           std::to_string(budget) + "-byte heap budget");
    const auto header = frame.value("header", "");
    if (!header.starts_with("jsonuictv" + std::to_string(FrameVersion) + ":") || header.size() != HeaderSize ||
        frame.value("layout_hash", "").size() != 5)
        failures.push_back("frame header lacks its version or layout hash");
    uint64_t previous = HeaderSize;
    for (const auto& section : frame.at("sections")) {
        const auto offset = section.at("offset").get<uint64_t>(), end = section.at("end").get<uint64_t>();
        if (offset < previous || end <= offset)
            failures.push_back("section " + section.at("name").get<std::string>() + " overlaps or is out of order");
        previous = end;
    }
    if (previous != fixed)
        failures.push_back("sections do not end at the fixed size");
    bool bounded = true;
    uint64_t worst = fixed;
    for (const auto& f : s.fields) {
        if (f.kind == "radix" && decimalDigits(f.radix - 1) > f.width)
            failures.push_back(f.name + " is " + std::to_string(f.width) + " digits wide but must hold " +
                               std::to_string(f.radix - 1));
        if (f.kind == "string" && f.max < 1)
            failures.push_back(f.name + " holds no bytes");
        if (f.kind == "heap") {
            if (f.max < 0)
                bounded = false;
            else
                worst += width + 3 + uint64_t(f.max);
        }
    }
    if (bounded && worst > ceiling)
        failures.push_back("worst-case frame of " + std::to_string(worst) + " bytes exceeds the " +
                           std::to_string(ceiling) + "-byte ceiling");
    return failures;
}
} // namespace jsonuic::detail
