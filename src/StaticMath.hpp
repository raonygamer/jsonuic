#pragma once
#include "Expression.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <optional>

namespace jsonuic::detail {
inline int64_t staticInteger(const Json& value, const SourceSpan& source) {
    if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<uint64_t>() > INT64_MAX))
        throw Failure("Expected a signed 64-bit integer", source);
    return value.get<int64_t>();
}

inline double staticNumber(const Json& value, const SourceSpan& source) {
    if (!value.is_number())
        throw Failure("Expected a compile-time number", source);
    return value.get<double>();
}

inline double finiteNumber(double value, const SourceSpan& source) {
    if (!std::isfinite(value))
        throw Failure("Non-finite compile-time result", source);
    return value;
}

inline Json staticArithmetic(const Json& left, const Token& op, const Json& right) {
    if (op.text == "%") {
        const auto a = staticInteger(left, op.span), b = staticInteger(right, op.span);
        if (!b)
            throw Failure("Remainder by zero", op.span);
        return b == -1 ? 0 : a % b;
    }
    if (left.is_number_integer() && right.is_number_integer())
        return arithmetic(staticInteger(left, op.span), op.text, staticInteger(right, op.span), op.span);
    const auto a = staticNumber(left, op.span), b = staticNumber(right, op.span);
    if (op.text == "/" && b == 0)
        throw Failure("Division by zero in constant expression", op.span);
    return finiteNumber(op.text == "+"   ? a + b
                        : op.text == "-" ? a - b
                        : op.text == "*" ? a * b
                                         : a / b,
                        op.span);
}

inline double rounded(double value, int64_t digits, const SourceSpan& source) {
    if (digits < 0 || digits > 15)
        throw Failure("Decimal precision must be between 0 and 15", source);
    double scale = 1;
    for (int64_t i = 0; i < digits; ++i)
        scale *= 10;
    return finiteNumber(std::round(value * scale) / scale, source);
}

// The value of an expression made only of numbers, or nothing when it has text, comparisons,
// references or a division by zero.
inline std::optional<Json> constantResult(const Json& pieces, const SourceSpan& source) {
    size_t at = 0;
    const auto next = [&]() -> std::string {
        return at < pieces.size() && pieces[at].is_string() ? pieces[at].get<std::string>() : "";
    };
    std::function<std::optional<Json>(int)> parse = [&](int minimum) -> std::optional<Json> {
        std::optional<Json> left;
        if (next() == "(") {
            ++at;
            left = parse(1);
            if (!left || next() != ")")
                return std::nullopt;
        } else {
            auto number = Json::parse(next(), nullptr, false);
            if (!number.is_number())
                return std::nullopt;
            left = std::move(number);
        }
        ++at;
        while (true) {
            const auto op = next();
            const int precedence = op == "+" || op == "-" ? 1 : op == "*" || op == "/" ? 2 : 0;
            if (!precedence || precedence < minimum)
                return left;
            ++at;
            const auto right = parse(precedence + 1);
            if (!right || (op == "/" && right->get<double>() == 0))
                return std::nullopt;
            left = staticArithmetic(*left, {op, source}, *right);
        }
    };
    auto result = parse(1);
    return at == pieces.size() ? result : std::nullopt;
}

// SplitMix64. Use explicit bit-to-number conversions so the standard library's
// distribution implementation and the order of compilation cannot affect a draw.
inline uint64_t mixSample(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

inline Json randomValue(const Json& low, const Json& high, std::optional<int64_t> digits, uint64_t key,
                        const SourceSpan& source) {
    auto bits = mixSample(key);
    if (!digits && low.is_number_integer() && high.is_number_integer()) {
        const auto a = staticInteger(low, source), b = staticInteger(high, source);
        if (a > b)
            throw Failure("!rand minimum exceeds maximum", source);
        const uint64_t width = uint64_t(b) - uint64_t(a) + 1;
        if (width) { // Zero denotes the full signed 64-bit range.
            while (bits < -width % width)
                bits = mixSample(++key);
            bits %= width;
        }
        return std::bit_cast<int64_t>(uint64_t(a) + bits);
    }
    const auto a = staticNumber(low, source), b = staticNumber(high, source);
    if (a > b)
        throw Failure("!rand minimum exceeds maximum", source);
    const double unit = static_cast<double>(bits >> 11) * 0x1p-53;
    const double value = std::lerp(a, b, unit);
    if (!digits)
        return value;
    return std::clamp(rounded(value, *digits, source), a, b);
}
} // namespace jsonuic::detail
