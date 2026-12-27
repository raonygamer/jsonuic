#include "Internal.hpp"
#include <cctype>

namespace jsonuic::detail {
std::vector<Token> lex(const std::string& file, const std::string& text, bool templateArguments) {
    const auto letter = [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
    };
    const auto digit = [](unsigned char ch) { return ch >= '0' && ch <= '9'; };
    std::vector<Token> result;
    result.reserve(text.size() / 5);
    size_t offset = 0;
    while (offset < text.size()) {
        const auto begin = offset;
        const auto ch = text[offset];
        if (std::isspace(static_cast<unsigned char>(ch))) {
            ++offset;
            continue;
        }
        if (text.compare(offset, 2, "//") == 0) {
            offset = text.find_first_of("\r\n", offset + 2);
            if (offset == std::string::npos)
                offset = text.size();
            continue;
        }
        if (text.compare(offset, 2, "/*") == 0) {
            const auto end = text.find("*/", offset + 2);
            if (end != std::string::npos) {
                offset = end + 2;
                continue;
            }
        }
        if (text.compare(offset, 2, "??") == 0) {
            offset += 2;
        } else if (ch == '"' || (templateArguments && ch == '\'')) {
            ++offset;
            while (offset < text.size() && text[offset] != ch && text[offset] != '\r' &&
                   text[offset] != '\n') {
                if (text[offset] == '\\') {
                    ++offset;
                    if (offset == text.size() || text[offset] == '\r' || text[offset] == '\n')
                        break;
                }
                ++offset;
            }
            if (offset == text.size() || text[offset] != ch)
                throw Failure("Unexpected character or unterminated string/comment",
                              {file, begin, begin + 1});
            ++offset;
            if (ch == '\'') {
                // Canonicalize only the inner literal. Keep the original byte span for diagnostics.
                std::string quoted = "\"";
                for (auto i = begin + 1; i < offset - 1; ++i) {
                    if (text[i] == '\\') {
                        if (text[i + 1] != '\'')
                            quoted += '\\';
                        ++i;
                    } else if (text[i] == '"')
                        quoted += '\\';
                    quoted += text[i];
                }
                quoted += '"';
                result.push_back({std::move(quoted), {file, begin, offset}});
                continue;
            }
        } else if (letter(ch) ||
                   ((ch == '!' || ch == '#') && offset + 1 < text.size() && letter(text[offset + 1]))) {
            ++offset;
            while (offset < text.size() && (letter(text[offset]) || digit(text[offset])))
                ++offset;
        } else if (digit(ch)) {
            ++offset;
            if (ch != '0')
                while (offset < text.size() && digit(text[offset]))
                    ++offset;
            if (offset + 1 < text.size() && text[offset] == '.' && digit(text[offset + 1])) {
                offset += 2;
                while (offset < text.size() && digit(text[offset]))
                    ++offset;
            }
            if (offset < text.size() && (text[offset] == 'e' || text[offset] == 'E')) {
                auto end = offset + 1;
                if (end < text.size() && (text[end] == '+' || text[end] == '-'))
                    ++end;
                if (end < text.size() && digit(text[end])) {
                    offset = end + 1;
                    while (offset < text.size() && digit(text[offset]))
                        ++offset;
                }
            }
        } else if (std::string_view("{}[]():;,<>.+*/%=-").find(ch) != std::string_view::npos)
            ++offset;
        else
            throw Failure("Unexpected character or unterminated string/comment", {file, begin, begin + 1});
        result.push_back({text.substr(begin, offset - begin), {file, begin, offset}});
    }
    result.push_back({"", {file, offset, offset}});
    return result;
}
} // namespace jsonuic::detail
