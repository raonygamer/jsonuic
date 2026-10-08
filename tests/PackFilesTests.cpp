#include "BedrockJsonUI/PackFiles.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
using bedrock::jsonui::PackFiles;
namespace fs = std::filesystem;
void check(bool ok) {
    if (!ok)
        throw std::runtime_error("Archive check failed");
}
void put32(std::string& s, size_t at, uint32_t n) {
    for (int i = 0; i < 4; ++i)
        s[at + i] = char(n >> (8 * i));
}
void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(s.data(), s.size());
}
std::string archive(std::vector<std::pair<std::string, std::string>> entries) {
    std::string out(16 + 256 * entries.size(), '\0');
    uint64_t magic = 0x267052A0B125277Dull;
    for (int i = 0; i < 8; ++i)
        out[i] = char(magic >> (8 * i));
    put32(out, 8, entries.size());
    put32(out, 12, 1);
    size_t offset = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& [name, data] = entries[i];
        size_t at = 16 + 256 * i;
        out[at] = char(name.size());
        out.replace(at + 1, name.size(), name);
        put32(out, at + 248, offset);
        put32(out, at + 252, data.size());
        out += data;
        offset += data.size();
    }
    return out;
}
int main(int argc, char** argv) {
    try {
        if (argc > 1) {
            auto files = PackFiles::list(argv[1], "ui");
            size_t bytes = 0;
            for (auto& p : files)
                bytes += PackFiles::read(p).size();
            std::cout << files.size() << " UI files; " << bytes << " bytes\n";
            return 0;
        }
        auto root = fs::temp_directory_path() /
                    ("brarchive-tests-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        struct Cleanup {
            fs::path p;
            ~Cleanup() {
                std::error_code ec;
                fs::remove_all(p, ec);
            }
        } cleanup{root};
        auto source = root / "__brarchive/ui.brarchive";
        write(source, archive({{"a.json", "first"},
                               {"nested/b.json", std::string("MCB\0\xff", 5)},
                               {"empty.json", ""},
                               {"a.json", "duplicate"}}));
        check(PackFiles::read(root / "ui/a.json") == "first");
        check(PackFiles::archived(root / "ui/a.json"));
        check(PackFiles::read(root / "ui/nested/b.json") == std::string("MCB\0\xff", 5));
        check(PackFiles::read(root / "ui/empty.json").empty());
        check(PackFiles::list(root, "ui").size() == 3);
        write(root / "ui/a.json", "loose");
        check(PackFiles::read(root / "ui/a.json") == "loose");
        check(!PackFiles::archived(root / "ui/a.json"));
        fs::remove(root / "ui/a.json");
        write(root / "__brarchive/ui/nested.brarchive", archive({{"b.json", "specific"}}));
        check(PackFiles::read(root / "ui/nested/b.json") == "specific");
        write(source, archive({{"a.json", "updated content"}}));
        check(PackFiles::read(root / "ui/a.json") == "updated content");
        check(!PackFiles::exists(root / "ui/missing.json"));
        auto good = archive({{"a.json", "abc"}});
        std::vector<std::string> bad = {"", good.substr(0, 15), good.substr(0, 80),
                                        good.substr(0, good.size() - 1), archive({{"../escape.json", "x"}})};
        auto oversized = good;
        put32(oversized, 8, 0xffffffff);
        bad.push_back(oversized);
        auto invalidName = good;
        invalidName[16] = char(255);
        bad.push_back(invalidName);
        auto invalidOffset = good;
        put32(invalidOffset, 16 + 248, 0xffffffff);
        bad.push_back(invalidOffset);
        auto invalidVersion = good;
        put32(invalidVersion, 12, 2);
        bad.push_back(invalidVersion);
        for (auto& data : bad) {
            write(source, data);
            PackFiles::clearCache();
            bool rejected = false;
            try {
                (void)PackFiles::list(root, "ui");
            } catch (const std::exception&) {
                rejected = true;
            }
            check(rejected);
        }
        // Two descriptors share a payload range, as in vanilla deduplicated archives.
        auto shared = archive({{"a.json", "abc"}, {"b.json", "abc"}});
        put32(shared, 16 + 256 + 248, 0);
        shared.resize(shared.size() - 3);
        write(source, shared);
        check(PackFiles::read(root / "ui/b.json") == "abc");
        std::cout << "Archive IO checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
