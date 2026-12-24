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
        if (textField(f) || arrayField(f))
            throw Failure(std::string(arrayField(f) ? "ResizableArray" : "Text") +
                              " fields need !transport(Binding, ...); the item-slot bus carries numbers",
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
namespace {
// "JSONUIC/" + two version digits + "/" + five hash digits + "/" + the address width + ":".
constexpr uint64_t PacketHeaderSize = 19;
// FrameRecords needs only the boundaries between adjacent records. The first
// start is fixed and the final end is the length of the packet itself.
uint64_t directoryWords(uint64_t count, bool records) {
    return records && count ? count - 1 : count * 4;
}
} // namespace
void packetLayout(Structure& s, int languageVersion, bool frameHeaps, bool frameRecords) {
    std::set<std::string> nativeNames;
    for (const auto& f : s.fields)
        if (!nativeNames.insert(nativeMember(f.name)).second)
            throw Failure("Ambiguous generated member property", f.source);
    // Every address (string offsets, ends, character counts and the heap size) has A digits.
    // A must count the largest possible address, which itself depends on A: widen until it fits.
    bool bounded = true;
    uint64_t textCapacity = 0;
    const auto addText = [&](const Field& f, uint64_t times) {
        if (f.max < 0)
            bounded = false;
        else
            textCapacity += times * (3 + uint64_t(f.max));
    };
    for (const auto& f : s.fields) {
        if (textField(f))
            addText(f, 1);
        if (arrayField(f))
            for (const auto& row : f.rows)
                if (textField(row))
                    addText(row, uint64_t(f.max));
    }
    // FrameRecords keeps one selected record in the variable tail, with no pointer in the prefix.
    const auto fieldWidth = [frameRecords](const Field& f, uint64_t a) -> uint64_t {
        if (frameRecords && !f.variants.empty())
            return 0;
        return f.kind == "radix" ? decimalDigits(f.radix - 1) : f.kind == "string" ? 2 * a : 3 * a;
    };
    const auto stride = [&](const Field& f, uint64_t a) {
        uint64_t total = 0;
        for (const auto& row : f.rows)
            total += fieldWidth(row, a);
        return total;
    };
    const auto capacityAt = [&](uint64_t a) {
        auto total = textCapacity;
        for (const auto& f : s.fields)
            if (arrayField(f))
                total += uint64_t(f.max) * stride(f, a);
        return total;
    };
    // Directory words and field widths both depend on the address width.
    std::set<std::string> sections;
    if (frameHeaps)
        for (const auto& field : s.fields)
            sections.insert(section(field.name));
    const auto firstFrame = [&](uint64_t a) {
        return PacketHeaderSize + a + (frameHeaps ? 3 + directoryWords(sections.size(), frameRecords) * a : 2);
    };
    const auto heapSeparators = frameRecords || sections.empty() ? 0 : (sections.size() - 1) * 2;
    uint64_t width = 1;
    const uint64_t heapLead = frameRecords ? 0 : (frameHeaps ? 2 : 3);
    const auto fixedSize = [&](uint64_t a) {
        uint64_t offset = firstFrame(a);
        std::string current;
        bool open = false;
        for (const auto& f : s.fields) {
            const auto name = section(f.name);
            if (!open || name != current) {
                offset += open ? (frameHeaps ? 3 : 4) : 2;
                current = name;
                open = true;
            }
            offset += arrayField(f) ? 2 * a : fieldWidth(f, a);
        }
        return offset + (open ? 1 : 0) + heapLead;
    };
    const uint64_t heapClose = frameRecords ? 0 : 1;
    for (;; ++width) {
        if (width > 9)
            throw Failure("Packet addresses need more than nine digits", s.source);
        const auto largest = bounded ? fixedSize(width) + heapSeparators + capacityAt(width) + heapClose : FrameCeiling;
        if (decimalDigits(largest) <= width)
            break;
    }
    Json frames = Json::array(), fields = Json::object(), strings = Json::array();
    uint64_t offset = firstFrame(width);
    const uint64_t heapSizeOffset = PacketHeaderSize + (frameHeaps ? 1 : 0);
    uint64_t start = 0;
    std::string current;
    bool open = false;
    std::string variant;
    const auto close = [&] {
        if (!open)
            return;
        auto& last = frames.back();
        if (!variant.empty()) {
            fields[variant]["relative_offset"] = offset - start;
            fields[variant]["offset"] = offset;
            variant.clear();
        }
        last["end"] = offset + 1;
        last["width"] = offset + 1 - start;
        offset += 1;
    };
    for (auto& f : s.fields) {
        const auto name = section(f.name);
        if (!open || name != current) {
            if (open) {
                close();
                if (!frameHeaps)
                    ++offset; // ',' separates frames in the shared format.
            }
            current = name;
            open = true;
            start = offset;
            frames.push_back({{"name", name}, {"offset", start}, {"presence_offset", start + 1}});
            offset += 2;
        }
        f.section = name;
        f.offset = offset;
        f.width = arrayField(f) ? 2 * width : fieldWidth(f, width);
        f.slot = 0;
        f.multiplier = 1;
        Json field = {{"kind", f.kind},
                      {"frame", name},
                      {"offset", f.offset},
                      {"relative_offset", f.offset - start},
                      {"width", f.width}};
        const auto numberInfo = [](const Field& f, Json& field) {
            field.update({{"min", f.min}, {"max", f.max}, {"radix", f.radix}});
            if (f.enumInfo.is_object())
                field["enum"] = f.enumInfo;
            if (f.transform.is_array())
                field["transform"] = f.transform;
        };
        const auto record = [&](auto&& self, std::vector<Field>& fields) -> Json {
            Json rows = Json::object();
            uint64_t at = 0;
            for (auto& row : fields) {
                row.offset = at;
                row.width = arrayField(row) ? 2 * width : fieldWidth(row, width);
                Json entry = {{"kind", row.kind}, {"relative_offset", at}, {"width", row.width}};
                if (row.kind == "radix")
                    numberInfo(row, entry);
                else if (arrayField(row)) {
                    if (!frameRecords)
                        throw Failure("ResizableArray in a variant requires FrameRecords", row.source);
                    auto cells = self(self, row.rows);
                    entry.update({{"count_at", at}, {"offset_at", at + width}, {"max_rows", row.max},
                                  {"stride", cells.at("stride")}, {"row_fields", std::move(cells.at("fields"))}});
                } else {
                    entry["offset_at"] = at;
                    if (row.kind == "string") {
                        entry["bytes"] = row.max;
                        entry["characters_at"] = at + width;
                    } else {
                        entry["max_bytes"] = row.max < 0 ? Json(nullptr) : Json(row.max);
                        entry["end_at"] = at + width;
                        entry["characters_at"] = at + 2 * width;
                    }
                }
                rows[row.name] = std::move(entry);
                at += row.width;
            }
            return Json{{"stride", at}, {"fields", std::move(rows)}};
        };
        for (auto& [key, members] : f.variants) {
            auto entry = record(record, members);
            if (entry.at("stride").get<uint64_t>() >= FrameCeiling)
                throw Failure("Variant record exceeds packet ceiling", f.source);
            field["variants"][key] = std::move(entry);
        }
        if (frameRecords && !f.variants.empty()) {
            if (!variant.empty())
                throw Failure("FrameRecords supports one variant per frame", f.source);
            variant = f.name;
            field["kind"] = "variant";
            field["tag_field"] = f.name.substr(0, f.name.size() - std::string_view("Payload").size()) + "Type";
        } else if (f.kind == "radix") {
            numberInfo(f, field);
        } else if (arrayField(f)) {
            // [count][offset] addresses consecutive records in the frame or the heap.
            auto row = record(record, f.rows);
            field.update({{"count_at", f.offset},
                          {"offset_at", f.offset + width},
                          {"max_rows", f.max},
                          {"stride", row.at("stride")},
                          {"row_fields", std::move(row.at("fields"))}});
        } else {
            // ConstantString: [offset][characters]; ResizableString: [offset][end][characters].
            f.heap = int64_t(strings.size());
            strings.push_back(f.name);
            field["string_index"] = f.heap;
            field["offset_at"] = f.offset;
            if (f.kind == "string") {
                field["bytes"] = f.max;
                field["characters_at"] = f.offset + width;
            } else {
                field["max_bytes"] = f.max < 0 ? Json(nullptr) : Json(f.max);
                field["end_at"] = f.offset + width;
                field["characters_at"] = f.offset + 2 * width;
            }
        }
        if (f.kind == "ItemSlot")
            throw Failure("ItemSlot fields cannot travel in a Binding transport", f.source);
        offset += f.width;
        fields[f.name] = std::move(field);
    }
    close();
    offset += heapLead;
    if (offset != fixedSize(width))
        throw Failure("Packet layout size mismatch", s.source);
    Json packet = {{"language_version", languageVersion},
                   {"binding", s.binding},
                   {"ceiling", FrameCeiling},
                   {"address_width", width},
                   {"heap_size_offset", heapSizeOffset},
                   {"fixed_size", offset},
                   {"heap_start", offset},
                   {"heap_capacity", bounded ? Json(capacityAt(width)) : Json(nullptr)},
                   {"text_lead", "\xC2\xA7r"}, // UTF-8 "§r", independent of the execution charset.
                   {"forbidden_text", "JSONUIC/"},
                   {"frames", frames},
                   {"fields", fields},
                   {"strings", strings}};
    if (frameRecords) {
        packet["frame_records"] = true;
        packet["heap_capacity"] = bounded ? Json(textCapacity) : Json(nullptr);
        packet.erase("heap_start");
        for (size_t i = 0; i + 1 < frames.size(); ++i)
            packet["frames"][i]["end_at"] = heapSizeOffset + (i + 1) * width;
    } else if (frameHeaps) {
        // Each decoder prepends this reserved marker locally so prefix subtraction is unambiguous.
        packet["heap_prefix"] = packet.at("forbidden_text");
        auto at = heapSizeOffset + width;
        for (auto& frame : packet["frames"]) {
            frame["directory_at"] = at;
            at += 4 * width;
        }
    }
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char byte : packet.dump()) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    auto digits = std::to_string(hash % 100000);
    digits.insert(0, 5 - digits.size(), '0');
    auto version = std::to_string(languageVersion);
    version.insert(0, version.size() < 2 ? 2 - version.size() : 0, '0');
    packet["layout_hash"] = digits;
    packet["header"] = "JSONUIC/" + version + "/" + digits + "/" + std::to_string(width) + ":";
    if (packet["header"].get<std::string>().size() != PacketHeaderSize)
        throw Failure("Packet header size changed", s.source);
    s.frame = std::move(packet);
    s.packet = true;
    s.slots = offset;
}
std::vector<std::string> validatePacket(const Structure& s) {
    std::vector<std::string> failures;
    if (s.transport != "Binding" || !s.packet || !s.frame.is_object())
        return {s.name + " is not a language 10 packet structure"};
    const auto& packet = s.frame;
    const auto fixed = packet.at("fixed_size").get<uint64_t>();
    const auto ceiling = packet.at("ceiling").get<uint64_t>();
    const auto width = packet.at("address_width").get<uint64_t>();
    const bool records = packet.value("frame_records", false);
    const uint64_t heapClose = records ? 0 : 1;
    if (fixed + heapClose > ceiling)
        failures.push_back("fixed size " + std::to_string(fixed) + " leaves no room under the " +
                           std::to_string(ceiling) + "-byte ceiling");
    const auto header = packet.value("header", "");
    if (!header.starts_with("JSONUIC/") || header.size() != PacketHeaderSize ||
        packet.value("layout_hash", "").size() != 5)
        failures.push_back("packet header lacks its version, layout hash or address width");
    uint64_t previous = PacketHeaderSize + width + 2;
    const bool privateHeaps = records || packet.contains("heap_prefix");
    if (privateHeaps)
        previous += 1 + width * directoryWords(packet.at("frames").size(), records);
    bool first = true;
    for (const auto& frame : packet.at("frames")) {
        const auto offset = frame.at("offset").get<uint64_t>(), end = frame.at("end").get<uint64_t>();
        if (offset != previous + (first || privateHeaps ? 0 : 1) || end <= offset)
            failures.push_back("frame " + frame.at("name").get<std::string>() + " overlaps or is out of order");
        previous = end;
        first = false;
    }
    if (previous + (records ? 0 : (privateHeaps ? 2 : 3)) != fixed)
        failures.push_back("frames do not end at the fixed size");
    bool bounded = true;
    uint64_t worst = fixed + heapClose;
    if (!records && privateHeaps && !packet.at("frames").empty())
        worst += 2 * (packet.at("frames").size() - 1);
    for (const auto& f : s.fields) {
        if (f.kind == "radix" && decimalDigits(f.radix - 1) > f.width)
            failures.push_back(f.name + " is " + std::to_string(f.width) + " digits wide but must hold " +
                               std::to_string(f.radix - 1));
        if (f.kind == "string" && f.max < 1)
            failures.push_back(f.name + " holds no bytes");
        if (textField(f)) {
            if (f.max < 0)
                bounded = false;
            else
                worst += 3 + uint64_t(f.max);
        }
        if (arrayField(f)) {
            const auto& info = packet.at("fields").at(f.name);
            worst += uint64_t(f.max) * info.at("stride").get<uint64_t>();
            for (const auto& row : f.rows)
                if (textField(row)) {
                    if (row.max < 0)
                        bounded = false;
                    else
                        worst += uint64_t(f.max) * (3 + uint64_t(row.max));
                }
        }
    }
    if (bounded && worst > ceiling)
        failures.push_back("worst-case packet of " + std::to_string(worst) + " bytes exceeds the " +
                           std::to_string(ceiling) + "-byte ceiling");
    if (decimalDigits(bounded ? worst : ceiling) > width)
        failures.push_back("address width " + std::to_string(width) + " cannot reach the largest address");
    return failures;
}
std::vector<std::string> validateFrame(const Structure& s) {
    if (s.packet)
        return validatePacket(s);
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
