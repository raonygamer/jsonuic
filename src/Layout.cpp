#include "Internal.hpp"
#include <algorithm>
#include <regex>
#include <set>

namespace bedrock::jsonui::detail {
uint64_t channelCapacity(const Field& field, uint64_t colorCapacity) {
    return field.channel == "color_count" ? (1u << 30) : colorCapacity;
}
void pack(Structure& s, uint64_t capacity) {
    if (s.countCarrier) capacity = 1u << 30;
    std::set<std::string> nativeNames;
    for (auto& f : s.fields) {
        if (!nativeNames.insert(nativeMember(f.name)).second)
            throw Failure("Ambiguous generated member property", f.source);
        if (f.collection.empty() && s.explicitCollection) f.explicitCollection = true;
        f.channel = s.countCarrier ? "color_count" : "color";
        if (s.countCarrier && f.kind == "radix" && f.scope != "collection")
            throw Failure("Color/count carriers require collection scope", f.source);
    }
    for (const auto& f : s.fields)
        if (f.kind == "radix" && f.radix > capacity)
            throw Failure("Field exceeds payload capacity; opt in to !carrier(30bit) for the 30-bit transport", f.source);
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
} // namespace bedrock::jsonui::detail
