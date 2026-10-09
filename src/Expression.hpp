#pragma once
#include "Internal.hpp"
#include <limits>
#include <memory>
#include <optional>

namespace bedrock::jsonui::detail {
inline int64_t arithmetic(int64_t a, const std::string& op, int64_t b, const SourceSpan& source) {
    constexpr auto low = std::numeric_limits<int64_t>::min();
    constexpr auto high = std::numeric_limits<int64_t>::max();
    bool overflow = false;
    if (op == "+")
        overflow = (b > 0 && a > high - b) || (b < 0 && a < low - b);
    else if (op == "-")
        overflow = (b < 0 && a > high + b) || (b > 0 && a < low + b);
    else if (op == "*") {
        if (a > 0)
            overflow = b > 0 ? a > high / b : b < low / a;
        else if (a < 0)
            overflow = b > 0 ? a < low / b : b < 0 && a < high / b;
    } else if (op == "/") {
        if (b == 0)
            throw Failure("Division by zero in constant expression", source);
        overflow = a == low && b == -1;
    }
    if (overflow)
        throw Failure("Integer overflow in constant expression", source);
    return op == "+" ? a + b : op == "-" ? a - b : op == "*" ? a * b : a / b;
}

// Keep the authored tree: folding never reassociates runtime values or changes
// float, string, comparison or boolean operations into integer arithmetic.
class IntegerExpression {
    struct Node {
        size_t begin = 0, end = 0;
        Json token;
        std::string operation;
        std::unique_ptr<Node> left, right;
        std::optional<int64_t> number;
    };
    const Json& pieces;
    SourceSpan source;
    size_t position = 0;
    static int precedence(const std::string& op) {
        if (op == "or")
            return 1;
        if (op == "and")
            return 2;
        if (op == "=" || op == "<" || op == ">")
            return 3;
        if (op == "+" || op == "-")
            return 4;
        if (op == "*" || op == "/")
            return 5;
        return -1;
    }
    std::unique_ptr<Node> parse(int minimum = 0) {
        if (position >= pieces.size())
            throw Failure("Incomplete expression", source);
        auto node = std::make_unique<Node>();
        const auto begin = position;
        const auto token = pieces[position++];
        if (token == "(") {
            node = parse();
            if (position >= pieces.size() || pieces[position++] != ")")
                throw Failure("Unclosed expression", source);
        } else if (token == "not") {
            node->operation = "not";
            node->right = parse(6);
        } else {
            node->token = token;
            if (token.is_string()) {
                const auto literal = Json::parse(token.get<std::string>(), nullptr, false);
                if (literal.is_number_integer()) {
                    if (literal.is_number_unsigned() &&
                        literal.get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max()))
                        throw Failure("Integer literal exceeds signed 64-bit range", source);
                    node->number = literal.get<int64_t>();
                }
            }
        }
        node->begin = begin;
        node->end = position;
        while (position < pieces.size() && pieces[position].is_string()) {
            auto op = pieces[position].get<std::string>();
            auto priority = precedence(op);
            if (priority < minimum)
                break;
            ++position;
            auto parent = std::make_unique<Node>();
            parent->begin = node->begin;
            parent->operation = op;
            parent->left = std::move(node);
            parent->right = parse(priority + 1);
            parent->end = position;
            if (priority >= 4 && parent->left->number && parent->right->number)
                parent->number = arithmetic(*parent->left->number, op, *parent->right->number, source);
            node = std::move(parent);
        }
        return node;
    }
    void append(const Node& node, Json& result, bool root = false) const {
        if (node.number && !root && !node.operation.empty()) {
            result.push_back(std::to_string(*node.number));
            return;
        }
        auto cursor = node.begin;
        for (const auto* child : {node.left.get(), node.right.get()}) {
            if (!child)
                continue;
            while (cursor < child->begin)
                result.push_back(pieces[cursor++]);
            append(*child, result);
            cursor = child->end;
        }
        while (cursor < node.end)
            result.push_back(pieces[cursor++]);
    }

public:
    IntegerExpression(const Json& value, SourceSpan span) : pieces(value), source(std::move(span)) {}

    Json lower(bool fold, bool constexprExpressions) {
        if (pieces.size() > 1024)
            throw Failure("Expression exceeds 1024 tokens", source);
        if (!fold && !constexprExpressions)
            return pieces;
        auto tree = parse();
        if (position != pieces.size())
            throw Failure("Unexpected expression token", source);
        if (tree->number && constexprExpressions)
            return *tree->number;
        if (!fold)
            return pieces;
        Json result = Json::array();
        append(*tree, result, true);
        return result;
    }
};
} // namespace bedrock::jsonui::detail
