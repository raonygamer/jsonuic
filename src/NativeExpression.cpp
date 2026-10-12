#include "NativeExpression.hpp"
#include <cctype>
#include <charconv>
#include <memory>
#include <optional>
#include <stdexcept>

namespace bedrock::jsonui::detail {
NativeType nativeType(const Json& value) {
    if (value.is_number_float())
        return NativeType::Float;
    if (value.is_number_integer())
        return NativeType::Integer;
    if (value.is_boolean())
        return NativeType::Boolean;
    if (value.is_string())
        return NativeType::String;
    return NativeType::Unknown;
}
namespace {
struct Node {
    std::string token;
    std::unique_ptr<Node> left, right;
    NativeType type = NativeType::Unknown;
    std::optional<int32_t> integer;
};
int precedence(const std::string& op) {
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
    if (op == "not" || op == "negate")
        return 6;
    return 7;
}
bool numeric(NativeType type) {
    return type == NativeType::Integer || type == NativeType::Float || type == NativeType::Boolean;
}
class Analyzer {
    std::vector<std::string> tokens;
    const NativeExpressionTypes& types;
    size_t cursor = 0;
    std::unique_ptr<Node> parse(int minimum = 1, size_t depth = 0) {
        if (depth > 256 || cursor >= tokens.size())
            throw std::runtime_error("Incomplete expression");
        auto node = std::make_unique<Node>();
        const auto token = tokens[cursor++];
        if (token == "(") {
            node = parse(1, depth + 1);
            if (cursor >= tokens.size() || tokens[cursor++] != ")")
                throw std::runtime_error("Unclosed expression");
        } else if (token == "not" || token == "-") {
            node->token = token == "-" ? "negate" : token;
            node->right = parse(6, depth + 1);
        } else {
            if (token == ")" || precedence(token) != 7)
                throw std::runtime_error("Invalid operand");
            node->token = token;
            int32_t number = 0;
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), number);
            if (parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size()) {
                node->integer = number;
                node->type = NativeType::Integer;
            } else if (types.contains(token))
                node->type = types.at(token);
            else if (token == "true" || token == "false")
                node->type = NativeType::Boolean;
            else if (token.front() == '\'' || token.front() == '"')
                node->type = NativeType::String;
        }
        while (cursor < tokens.size()) {
            const auto op = tokens[cursor];
            const auto priority = precedence(op);
            if (priority == 7 || priority == 6 || priority < minimum)
                break;
            ++cursor;
            auto parent = std::make_unique<Node>();
            parent->token = op;
            parent->left = std::move(node);
            parent->right = parse(priority + 1, depth + 1);
            node = std::move(parent);
        }
        return node;
    }
    static NativeType infer(const Node& node) {
        if (!node.right)
            return node.type;
        if (node.token == "not" || node.token == "and" || node.token == "or" || node.token == "=" ||
            node.token == "<" || node.token == ">")
            return NativeType::Boolean;
        const auto a = node.left ? node.left->type : NativeType::Integer;
        const auto b = node.right->type;
        if (!numeric(a) || !numeric(b))
            return NativeType::Unknown;
        // Native division by zero returns the unchanged left token, including
        // its type. Do not infer an integer cast or float promotion in that case.
        if (node.token == "/") {
            if (node.right->integer == 0)
                return a;
            if (!node.right->integer &&
                (a == NativeType::Boolean || (a == NativeType::Integer && b == NativeType::Float)))
                return NativeType::Unknown;
        }
        return a == NativeType::Float || b == NativeType::Float ? NativeType::Float : NativeType::Integer;
    }
    static void simplify(std::unique_ptr<Node>& node) {
        if (node->left)
            simplify(node->left);
        if (node->right)
            simplify(node->right);
        node->type = infer(*node);
        if (!node->left || !node->right)
            return;
        const auto integer = [&](int value) { return node->right->integer == value; };
        // Boolean +0/*1 are casts. Float +0 can change signed zero and Float *1
        // must retain its type. Unknown/string tokens have overloaded operators.
        if (node->left->type == NativeType::Integer &&
            (((node->token == "+" || node->token == "-") && integer(0)) ||
             ((node->token == "*" || node->token == "/") && integer(1)))) {
            node = std::move(node->left);
            return;
        }
        if (node->token == "=" && node->left->type == NativeType::Boolean && node->right->token == "true")
            node = std::move(node->left);
    }

public:
    Analyzer(const std::string& expression, const NativeExpressionTypes& types) : types(types) {
        for (size_t i = 0; i < expression.size();) {
            const char ch = expression[i];
            if (std::isspace(static_cast<unsigned char>(ch))) {
                ++i;
                continue;
            }
            const auto begin = i++;
            if (ch == '\'' || ch == '"') {
                bool escaped = false, closed = false;
                for (; i < expression.size(); ++i) {
                    const char next = expression[i];
                    if (escaped)
                        escaped = false;
                    else if (next == '\\')
                        escaped = true;
                    else if (next == ch) {
                        ++i;
                        closed = true;
                        break;
                    }
                }
                if (!closed)
                    throw std::runtime_error("Unclosed string");
            } else if (std::string("()+-*/=<>").find(ch) == std::string::npos) {
                while (i < expression.size() && !std::isspace(static_cast<unsigned char>(expression[i])) &&
                       std::string("()+-*/=<>").find(expression[i]) == std::string::npos)
                    ++i;
            }
            tokens.push_back(expression.substr(begin, i - begin));
            if (tokens.size() > 32768)
                throw std::runtime_error("Expression too large");
        }
    }
    std::unique_ptr<Node> tree(bool optimize) {
        auto result = parse();
        if (cursor != tokens.size())
            throw std::runtime_error("Unexpected token");
        if (optimize)
            simplify(result);
        else {
            std::function<void(Node&)> visit = [&](Node& node) {
                if (node.left)
                    visit(*node.left);
                if (node.right)
                    visit(*node.right);
                node.type = infer(node);
            };
            visit(*result);
        }
        return result;
    }
};
std::string emit(const Node& node, int parent = 0, bool right = false) {
    if (!node.right)
        return node.token;
    const auto priority = precedence(node.token);
    std::string result;
    if (!node.left)
        result = (node.token == "negate" ? "-" : "not ") + emit(*node.right, priority);
    else
        result = emit(*node.left, priority) + " " + node.token + " " + emit(*node.right, priority, true);
    // Equal-precedence right subtrees remain grouped: no reassociation, including
    // integer division, overflow, overloaded strings and float32 rounding.
    if (priority < parent || (right && priority == parent))
        result = "(" + result + ")";
    return result;
}
std::string delimiters(const std::string& expression) {
    std::string safe;
    char quote = 0;
    bool escaped = false;
    for (size_t i = 0; i < expression.size(); ++i) {
        const auto ch = expression[i];
        if (quote) {
            safe += ch;
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == quote)
                quote = 0;
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            safe += ch;
            continue;
        }
        if (ch == ')')
            while (!safe.empty() && std::isspace(static_cast<unsigned char>(safe.back())))
                safe.pop_back();
        if (std::isspace(static_cast<unsigned char>(ch)) && !safe.empty() && safe.back() == '(')
            continue;
        safe += ch;
        if (ch != ')')
            continue;
        size_t next = i + 1;
        while (next < expression.size() && std::isspace(static_cast<unsigned char>(expression[next])))
            ++next;
        if (next < expression.size() && expression[next] == ')')
            safe += " + 0";
    }
    return safe;
}
} // namespace
std::string simplifyNativeExpression(const std::string& expression, const NativeExpressionTypes& types) {
    try {
        const auto tree = Analyzer(expression, types).tree(true);
        // Keep the native expression marker even when reduced to a single atom.
        auto result = delimiters("(" + emit(*tree) + ")");
        // A delimiter separator on a unary boolean expression can itself be an
        // integer cast. Keep the original boolean result at the binding boundary.
        if (tree->type == NativeType::Boolean &&
            Analyzer(result, types).tree(false)->type != NativeType::Boolean)
            result = "(" + result + " = true)";
        return result;
    } catch (const std::runtime_error&) {
        return delimiters(expression);
    }
}
NativeType nativeExpressionType(const std::string& expression, const NativeExpressionTypes& types) {
    try {
        return Analyzer(expression, types).tree(false)->type;
    } catch (const std::runtime_error&) {
        return NativeType::Unknown;
    }
}
std::string nativeExpression(const std::string& expression) {
    // A bare property import must remain a bare property (and notification source).
    return expression.starts_with('(') ? simplifyNativeExpression(expression) : expression;
}
void optimizeGeneratedExpressions(Context& context, Json& document, const GeneratedBindingTargets& targets,
                                  const NativeExpressionTypes& rawTypes, const BindingSourceOwners& owners) {
    size_t expressions = 0, saved = 0;
    for (const auto& [path, generated] : targets) {
        auto& control = document[Json::json_pointer(path)];
        if (!control.contains("bindings"))
            continue;
        NativeExpressionTypes types;
        for (const auto& [key, value] : control.items())
            if (key.starts_with('$') && !value.is_string())
                types[key] = nativeType(value);
        // Bags provide literal storage only. A default value is not evidence for
        // the type of an authored runtime binding writing into that same property.
        const auto bag = control.value("property_bag", Json::object());
        for (const auto& [key, value] : bag.items())
            if (key.starts_with("#jx_literal_"))
                types[key] = nativeType(value);
        for (auto& binding : control["bindings"]) {
            const auto target = binding.value("target_property_name", "");
            if (!generated.contains(target))
                continue;
            auto inputs = types;
            if (binding.contains("source_control_name")) {
                // Runtime properties come from the source bag, never local outputs.
                for (auto it = inputs.begin(); it != inputs.end();)
                    if (it->first.starts_with('#'))
                        it = inputs.erase(it);
                    else
                        ++it;
                if (owners.contains({path, target}))
                    inputs.insert(rawTypes.begin(), rawTypes.end());
            }
            const auto expression = binding.value("source_property_name", "");
            types[target] = nativeExpressionType(expression, inputs);
            if (!expression.starts_with('('))
                continue;
            const auto simplified = simplifyNativeExpression(expression, inputs);
            if (simplified != expression) {
                binding["source_property_name"] = simplified;
                ++expressions;
                saved += expression.size() > simplified.size() ? expression.size() - simplified.size() : 0;
            }
        }
    }
    auto& stats = context.result.optimizationStatistics["expressions"];
    if (stats.is_null())
        stats = Json::object();
    stats["simplified"] = stats.value("simplified", size_t{0}) + expressions;
    stats["saved_bytes"] = stats.value("saved_bytes", size_t{0}) + saved;
}
} // namespace bedrock::jsonui::detail
