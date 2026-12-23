#include "NativeExpression.hpp"
#include <cctype>
#include <charconv>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace jsonuic::detail {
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
    mutable std::optional<std::string> serialized;
    size_t cost = 0;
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
        // Under the same boolean guard an integer mask is exactly one.
        // Float multiplication is excluded (NaN/signed-zero semantics).
        if (node->token == "and" && node->right->type == NativeType::Boolean && node->left->token == ">" &&
            node->left->right->integer == 0) {
            auto& product = node->left->left;
            if (product->token == "*" && product->left->type == NativeType::Integer &&
                product->right->type == NativeType::Boolean) {
                std::function<bool(const Node&, const Node&)> equal = [&](const Node& a, const Node& b) {
                    return a.token == b.token && bool(a.left) == bool(b.left) &&
                           bool(a.right) == bool(b.right) && (!a.left || equal(*a.left, *b.left)) &&
                           (!a.right || equal(*a.right, *b.right));
                };
                if (equal(*product->right, *node->right))
                    product = std::move(product->left);
            }
        }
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
// Text operators: + and - with a text operand concatenate or remove, and a text
// left operand of * is a format string.
bool textual(const Node& node) {
    if (!node.right)
        return node.type == NativeType::String;
    if (node.token == "+" || node.token == "-")
        return (node.left && textual(*node.left)) || textual(*node.right);
    if (node.token == "*")
        return node.left && textual(*node.left);
    return false;
}
// Native UIEval can swallow adjacent closing groups, so a group ending in another
// group's ')' gets a neutral operand before its own. The operand binds at +
// precedence: to the whole group, or below a comparison, and or or to its rightmost
// operand. 0 is neutral for numbers; text + 0 appends "0", so text takes ''.
std::string separator(const Node& node) {
    const Node* operand = &node;
    while (operand->left && operand->right && precedence(operand->token) < precedence("+"))
        operand = operand->right.get();
    return textual(*operand) ? " + ''" : " + 0";
}
std::string emit(const Node& node, int parent = 0, bool right = false) {
    if (!node.right)
        return node.token;
    const auto priority = precedence(node.token);
    if (!node.serialized) {
        if (!node.left)
            node.serialized = (node.token == "negate" ? "-" : "not ") + emit(*node.right, priority);
        else
            node.serialized =
                emit(*node.left, priority) + " " + node.token + " " + emit(*node.right, priority, true);
    }
    std::string result = *node.serialized;
    // Equal-precedence right subtrees remain grouped: no reassociation, including
    // integer division, overflow, overloaded strings and float32 rounding.
    if (priority < parent || (right && priority == parent)) {
        if (result.back() == ')')
            result += separator(node);
        result = "(" + result + ")";
    }
    return result;
}
// A whole expression in its marker group, separated like any inner group.
std::string group(const Node& node) {
    auto result = emit(node);
    if (result.back() == ')')
        result += separator(node);
    return "(" + result + ")";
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
std::vector<std::pair<std::string, std::string>>
extractNativeCommonExpressions(std::vector<std::string>& expressions,
                               const std::function<std::string()>& fresh, size_t limit,
                               size_t compactTokenBytes, size_t maxDepth, const Options& options) {
    ProfileScope profile(options, "Parse expression trees");
    std::vector<std::unique_ptr<Node>> trees;
    const NativeExpressionTypes types;
    try {
        trees.resize(expressions.size());
        size_t bytes = 0;
        for (const auto& expression : expressions)
            bytes += expression.size();
        // Small batches stay on the calling thread. Workers own disjoint trees;
        // all host callbacks and helper allocation remain on the calling thread.
        const auto requested =
            options.workerCount ? options.workerCount : std::min(4u, std::thread::hardware_concurrency());
        const size_t threshold = options.workerCount ? 32768 : 262144;
        const auto workers =
            bytes >= threshold ? std::min<size_t>(std::max(1u, requested), expressions.size()) : 1;
        ProfileScope batchProfile(options, workers > 1 ? "Parallel batch" : "Serial batch");
        auto parse = [&](size_t worker) {
            for (size_t i = worker; i < expressions.size(); i += workers) {
                trees[i] = Analyzer(expressions[i], types).tree(false);
                emit(*trees[i]);
            }
        };
        std::vector<std::future<void>> tasks;
        for (size_t worker = 1; worker < workers; ++worker)
            tasks.push_back(std::async(std::launch::async, parse, worker));
        parse(0);
        for (auto& task : tasks)
            task.get();
    } catch (const std::exception&) {
        return {};
    }
    std::vector<std::pair<std::string, std::string>> helpers;
    std::map<std::string, size_t> depths;
    struct Price {
        size_t bytes, depth;
    };
    std::unordered_map<std::string, Price> prices;
    profile.step("Search and extract helpers");
    struct Candidate {
        size_t count = 0, cost = 0;
    };
    std::unordered_map<std::string, Candidate> candidates;
    std::function<void(Node&)> collect = [&](Node& node) {
        if (!node.right)
            return;
        collect(*node.right);
        if (node.left)
            collect(*node.left);
        node.cost = (node.token == "/" ? 4 : 1) + node.right->cost + (node.left ? node.left->cost : 0);
        if (!node.serialized)
            emit(node);
        auto& candidate = candidates[*node.serialized];
        ++candidate.count;
        candidate.cost = node.cost;
    };
    {
        ProfileScope initial(options, "Collect and serialize candidates");
        for (auto& tree : trees)
            collect(*tree);
    }
    std::function<void(const Node&)> remove = [&](const Node& node) {
        if (!node.right)
            return;
        --candidates.at(*node.serialized).count;
        remove(*node.right);
        if (node.left)
            remove(*node.left);
    };
    for (size_t iteration = 0; iteration < limit; ++iteration) {
        ProfileScope iterationProfile(options, "Score candidates");
        std::string best;
        size_t benefit = 0, bestBytes = 0, bestDepth = 0;
        for (const auto& [expression, candidate] : candidates) {
            if (candidate.count < 2)
                continue;
            auto price = prices.find(expression);
            if (price == prices.end()) {
                size_t depth = 1;
                const auto priced = rewriteNativeTokens(expression, [&](const auto& token) {
                    if (depths.contains(token))
                        depth = std::max(depth, depths.at(token) + 1);
                    return compactTokenBytes && token.starts_with('#') ? std::string(compactTokenBytes, 'x')
                                                                       : token;
                });
                price = prices.emplace(expression, Price{priced.size(), depth}).first;
            }
            const auto [pricedBytes, depth] = price->second;
            if (depth > maxDepth)
                continue;
            // Charge for the emitted helper binding and every reference. Divisions
            // have a higher static weight; this is not a frame-time prediction.
            const auto referenceBytes = compactTokenBytes ? compactTokenBytes : size_t{16};
            const auto oldBytes = pricedBytes * candidate.count;
            const auto newBytes = pricedBytes + referenceBytes * (candidate.count + 1) + 96;
            const auto saved = candidate.cost * (candidate.count - 1);
            if (oldBytes <= newBytes || saved < 4)
                continue;
            const auto bytes = oldBytes - newBytes;
            // Preserve the former ordered-map tie break regardless of hash iteration order.
            if (saved > benefit ||
                (saved == benefit && (bytes > bestBytes || (bytes == bestBytes && expression < best)))) {
                best = expression;
                benefit = saved;
                bestBytes = bytes;
                bestDepth = depth;
            }
        }
        if (best.empty())
            break;
        iterationProfile.step("Replace selected subtrees");
        const auto name = fresh();
        depths[name] = bestDepth;
        helpers.emplace_back(name, nativeExpression("(" + best + ")"));
        std::function<bool(std::unique_ptr<Node>&)> replace = [&](auto& node) {
            if (!node->right)
                return false;
            if (*node->serialized == best) {
                remove(*node);
                node = std::make_unique<Node>();
                node->token = name;
                return true;
            }
            const bool leftChanged = node->left && replace(node->left);
            const bool rightChanged = replace(node->right);
            if (leftChanged || rightChanged) {
                --candidates.at(*node->serialized).count;
                node->serialized.reset();
                emit(*node);
                node->cost =
                    (node->token == "/" ? 4 : 1) + node->right->cost + (node->left ? node->left->cost : 0);
                auto& candidate = candidates[*node->serialized];
                ++candidate.count;
                candidate.cost = node->cost;
            }
            return leftChanged || rightChanged;
        };
        for (auto& tree : trees)
            replace(tree);
    }
    profile.step("Emit rewritten expressions");
    if (!helpers.empty())
        for (size_t i = 0; i < trees.size(); ++i)
            expressions[i] = nativeExpression(group(*trees[i]));
    return helpers;
}
std::optional<size_t> nativeExpressionCost(const std::string& expression) {
    try {
        const NativeExpressionTypes types;
        const auto root = Analyzer(expression, types).tree(false);
        std::function<size_t(const Node&)> count = [&](const Node& node) {
            return (node.right ? 1 + count(*node.right) : 0) + (node.left ? count(*node.left) : 0);
        };
        return count(*root);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
std::optional<std::string>
parameterizeNativeExpressions(const std::vector<std::string>& expressions,
                              const std::function<std::string(const std::vector<Json>&)>& hole) {
    try {
        std::vector<std::unique_ptr<Node>> trees;
        std::vector<Node*> roots;
        const NativeExpressionTypes types;
        for (const auto& expression : expressions) {
            if (!expression.starts_with('('))
                return std::nullopt;
            trees.push_back(Analyzer(expression, types).tree(false));
            roots.push_back(trees.back().get());
        }
        std::function<bool(const std::vector<Node*>&)> compatible = [&](const auto& nodes) {
            const auto& first = *nodes.front();
            for (const auto* node : nodes)
                if (bool(node->left) != bool(first.left) || bool(node->right) != bool(first.right))
                    return false;
            if (!first.right) {
                if (std::all_of(nodes.begin(), nodes.end(),
                                [&](auto* node) { return node->token == first.token; }))
                    return true;
                return std::all_of(nodes.begin(), nodes.end(), [&](auto* node) {
                    return first.integer ? node->integer.has_value()
                                         : first.token.starts_with('#') && node->token.starts_with('#');
                });
            }
            for (auto* node : nodes)
                if (node->token != first.token)
                    return false;
            std::vector<Node*> left, right;
            for (auto* node : nodes) {
                if (node->left)
                    left.push_back(node->left.get());
                right.push_back(node->right.get());
            }
            return (left.empty() || compatible(left)) && compatible(right);
        };
        if (roots.empty() || !compatible(roots))
            return std::nullopt;
        std::function<void(const std::vector<Node*>&)> unify = [&](const auto& nodes) {
            auto& first = *nodes.front();
            if (!first.right) {
                if (std::all_of(nodes.begin(), nodes.end(),
                                [&](auto* node) { return node->token == first.token; }))
                    return;
                std::vector<Json> values;
                for (auto* node : nodes)
                    values.push_back(node->integer ? Json(*node->integer) : Json(node->token));
                first.token = hole(values);
                return;
            }
            std::vector<Node*> left, right;
            for (auto* node : nodes) {
                if (node->left)
                    left.push_back(node->left.get());
                right.push_back(node->right.get());
            }
            if (!left.empty())
                unify(left);
            unify(right);
        };
        unify(roots);
        return nativeExpression(group(*roots.front()));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
std::string simplifyNativeExpression(const std::string& expression, const NativeExpressionTypes& types) {
    try {
        const auto tree = Analyzer(expression, types).tree(true);
        // Keep the native expression marker even when reduced to a single atom.
        auto result = delimiters(group(*tree));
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
std::string nativeExpression(const std::string& expression, const NativeExpressionTypes& types) {
    // A bare property import must remain a bare property (and notification source).
    return expression.starts_with('(') ? simplifyNativeExpression(expression, types) : expression;
}
void optimizeGeneratedExpressions(Context& context, Json& document, const GeneratedBindingTargets& targets,
                                  const NativeExpressionTypes& rawTypes, const BindingSourceOwners& owners) {
    size_t expressions = 0, saved = 0;
    for (const auto& [path, generated] : targets) {
        ProfileScope profile(context.options, "Collect control types");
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
        profile.step("Rewrite control expressions");
        for (auto& binding : control["bindings"]) {
            ProfileScope bindingProfile(context.options, "Resolve input types");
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
            bindingProfile.step("Infer expression type");
            types[target] = nativeExpressionType(expression, inputs);
            if (!expression.starts_with('('))
                continue;
            bindingProfile.step("Parse and simplify expression");
            const auto simplified = simplifyNativeExpression(expression, inputs);
            bindingProfile.step("Apply simplified expression");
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
} // namespace jsonuic::detail
