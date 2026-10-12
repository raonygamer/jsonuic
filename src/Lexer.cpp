#include "Internal.hpp"
#include <algorithm>
#include <regex>
#include <set>

namespace bedrock::jsonui::detail {
std::vector<Token> lex(const std::string& file, const std::string& text) {
    // Anchored token recognition only; nesting is handled by the parser.
    static const std::regex token(
        R"jx((\s+|//[^\r\n]*|/\*[\s\S]*?\*/)|("(?:[^"\\\r\n]|\\.)*")|([!#]?[A-Za-z_][A-Za-z_0-9]*)|((?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)|([{}\[\]():;,<>.+*/=\-]))jx");
    std::vector<Token> result;
    size_t offset = 0;
    while (offset < text.size()) {
        std::match_results<std::string::const_iterator> match;
        if (!std::regex_search(text.begin() + static_cast<ptrdiff_t>(offset), text.end(), match, token,
                               std::regex_constants::match_continuous))
            throw Failure("Unexpected character or unterminated string/comment", {file, offset, offset + 1});
        const auto length = static_cast<size_t>(match.length());
        if (!match[1].matched)
            result.push_back({match.str(), {file, offset, offset + length}});
        offset += length;
    }
    result.push_back({"", {file, offset, offset}});
    return result;
}
} // namespace bedrock::jsonui::detail
