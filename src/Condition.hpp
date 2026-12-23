#pragma once
#include "Expression.hpp"
#include <functional>

namespace jsonuic::detail {
// Compile-time conditions for !requires and !compiler_assert. Values are integers
// (booleans are 0/1). An object piece the resolver cannot decide is unknown:
// unknown operands make the result unknown unless and/or already decide it.
class Condition {
public:
    using Value = std::optional<int64_t>;
    using Resolver = std::function<Value(const Json& piece)>;
    Condition(const Json& pieces, SourceSpan source, Resolver resolver)
        : pieces(pieces), source(std::move(source)), resolver(std::move(resolver)) {}
    Value evaluate() {
        if (pieces.empty())
            throw Failure("Empty condition", source);
        auto value = parse(0, 0);
        if (position != pieces.size())
            throw Failure("Unexpected token in condition", source);
        return value;
    }

private:
    const Json& pieces;
    SourceSpan source;
    Resolver resolver;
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
    Value primary(size_t depth) {
        if (position >= pieces.size())
            throw Failure("Incomplete condition", source);
        const auto& piece = pieces[position++];
        if (piece.is_object())
            return resolver(piece);
        const auto token = piece.get<std::string>();
        if (token == "(") {
            auto value = parse(0, depth + 1);
            if (position >= pieces.size() || pieces[position++] != ")")
                throw Failure("Unclosed condition", source);
            return value;
        }
        if (token == "not") {
            auto value = parse(6, depth + 1);
            return value ? Value(*value == 0) : std::nullopt;
        }
        if (token == "true" || token == "false")
            return token == "true";
        const auto literal = Json::parse(token, nullptr, false);
        if (!literal.is_number_integer())
            throw Failure("Compile-time conditions take integers, booleans and predicates; received " + token,
                          source);
        if (literal.is_number_unsigned() &&
            literal.get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max()))
            throw Failure("Integer literal exceeds signed 64-bit range", source);
        return literal.get<int64_t>();
    }
    Value parse(int minimum, size_t depth) {
        if (depth > 128)
            throw Failure("Maximum condition depth exceeded", source);
        auto left = primary(depth);
        while (position < pieces.size() && pieces[position].is_string()) {
            const auto op = pieces[position].get<std::string>();
            const auto priority = precedence(op);
            if (priority < 0 || priority < minimum)
                break;
            ++position;
            const auto right = parse(priority + 1, depth + 1);
            if (op == "and")
                left = (left && !*left) || (right && !*right) ? Value(0)
                       : left && right                       ? Value(1)
                                                             : std::nullopt;
            else if (op == "or")
                left = (left && *left) || (right && *right) ? Value(1)
                       : left && right                     ? Value(0)
                                                           : std::nullopt;
            else if (!left || !right)
                left = std::nullopt;
            else if (op == "=")
                left = *left == *right;
            else if (op == "<")
                left = *left < *right;
            else if (op == ">")
                left = *left > *right;
            else
                left = arithmetic(*left, op, *right, source);
        }
        return left;
    }
};
} // namespace jsonuic::detail
