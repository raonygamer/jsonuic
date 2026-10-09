#include "Internal.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <tuple>

namespace bedrock::jsonui::detail {
// Bounded deterministic multistart best-fit. Exact integer products decide fit;
// floating point only chooses candidate orders, never field locations or bounds.
void packFree(Structure& s, uint64_t capacity) {
    if (s.countCarrier) capacity = 1u << 30;
    for (auto& f : s.fields) f.channel = s.countCarrier ? "color_count" : "color";
    for (const auto& f : s.fields)
        if (f.kind == "radix" && f.radix > capacity)
            throw Failure("Field exceeds pack group payload capacity", f.source);
    using Key = std::tuple<std::string, std::string, std::string>;
    std::map<Key, std::vector<size_t>> compatible;
    std::vector<size_t> items;
    for (size_t i = 0; i < s.fields.size(); ++i) {
        auto& f = s.fields[i];
        if (f.collection.empty()) f.collection = s.collection;
        if (f.kind == "radix") compatible[{f.collection, f.scope, f.condition}].push_back(i);
        else items.push_back(i);
    }
    uint64_t slot = 0;
    uint32_t seed = 0x6d2b79f5;
    auto random = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed / 4294967296.0; };
    for (const auto& [key, fields] : compatible) {
        struct Bin { uint64_t product = 1; std::vector<size_t> fields; };
        std::vector<Bin> best;
        double bits = 0;
        for (auto i : fields) bits += std::log2(static_cast<double>(s.fields[i].radix));
        const auto lower = std::max<size_t>(1, static_cast<size_t>(std::ceil(bits / std::log2(static_cast<double>(capacity)) - 1e-10)));
        // Bound total fitting work for large groups, independently of wall-clock speed.
        const size_t attempts = std::max<size_t>(1, std::min<size_t>(4096, 30000000 / std::max<size_t>(1, fields.size() * fields.size())));
        for (size_t trial = 0; trial < attempts; ++trial) {
            std::vector<std::pair<double, size_t>> order;
            for (auto i : fields) order.emplace_back(std::log2(static_cast<double>(s.fields[i].radix)) +
                (trial == 0 ? 0 : (random() - 0.5) * (trial % 2 ? 5 : 16)), i);
            std::sort(order.begin(), order.end(), [](auto a, auto b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            std::vector<Bin> bins;
            for (auto [score, i] : order) {
                const auto radix = s.fields[i].radix;
                size_t selected = bins.size();
                for (size_t b = 0; b < bins.size(); ++b)
                    if (bins[b].product <= capacity / radix && (selected == bins.size() || bins[b].product > bins[selected].product)) selected = b;
                if (selected == bins.size()) bins.push_back({});
                bins[selected].fields.push_back(i);
                bins[selected].product *= radix;
            }
            if (best.empty() || bins.size() < best.size()) best = std::move(bins);
            if (best.size() == lower) break;
        }
        // Canonical order makes emitted decoders and offsets stable for equal input.
        for (auto& bin : best) std::sort(bin.fields.begin(), bin.fields.end());
        std::sort(best.begin(), best.end(), [](const auto& a, const auto& b) { return a.fields.front() < b.fields.front(); });
        for (auto& bin : best) {
            uint64_t multiplier = 1;
            for (auto i : bin.fields) { s.fields[i].slot = slot; s.fields[i].multiplier = multiplier; multiplier *= s.fields[i].radix; }
            ++slot;
        }
    }
    for (auto i : items) { s.fields[i].slot = slot++; s.fields[i].multiplier = 0; }
    s.slots = slot;
}
} // namespace bedrock::jsonui::detail
