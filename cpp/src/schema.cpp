#include "agent_protocols.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <string_view>

namespace agent_protocols {
namespace {
using Registry = std::map<std::string, Json>;

const Registry& registry() {
    static const Registry schemas{
#include "schema_registry.inc"
    };
    return schemas;
}

// このリポジトリの v2 スキーマが使う語彙だけを扱う。外部参照の取得はしない。
const Json& resolve(const Json& root, const Json& node) {
    if (!node.contains("$ref")) return node;
    const auto& ref = node.at("$ref").get_ref<const std::string&>();
    if (ref == registry().at("common").at("$id").get_ref<const std::string&>())
        return registry().at("common");
    if (ref.starts_with("#/$defs/")) return root.at(Json::json_pointer(ref.substr(1)));
    throw ProtocolException("Unknown schema reference: " + ref);
}

bool matchesType(const Json& x, const std::string& type) {
    if (type == "object") return x.is_object();
    if (type == "array") return x.is_array();
    if (type == "string") return x.is_string();
    if (type == "boolean") return x.is_boolean();
    if (type == "integer") return x.is_number_integer() ||
        (x.is_number_float() && std::trunc(x.get<double>()) == x.get<double>());
    throw ProtocolException("Unknown schema type: " + type);
}

bool matchesPattern(const std::string& s, const std::string& pattern) {
    if (pattern == "Z$") return s.ends_with('Z');
    if (pattern == "^[a-z0-9][a-z0-9._-]*$") {
        constexpr std::string_view start = "abcdefghijklmnopqrstuvwxyz0123456789";
        return !s.empty() && start.find(s[0]) != start.npos &&
               s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == s.npos;
    }
    // 残りはすべて固定長の型付き ULID。
    if (!pattern.ends_with("{26}$")) throw ProtocolException("Unsupported schema pattern");
    if (s.size() > 48) return false;
    thread_local std::map<std::string, std::regex> compiled;
    return std::regex_match(s, compiled.try_emplace(pattern, pattern).first->second);
}

std::string pointerToken(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (c == '~') out += "~0";
        else if (c == '/') out += "~1";
        else out += c;
    }
    return out;
}

using Names = std::set<std::string>;
void check(const Json& root, const Json& raw, const Json& value,
           const std::string& path, Json& errors, Names* parent = nullptr) {
    const auto& rule = resolve(root, raw);
    const auto report = [&](const std::string& code, const std::string& message,
                            const std::string& suffix = "") {
        const auto location = path + suffix;
        errors.push_back(protocolError("SCHEMA_" + code, location.empty() ? "/" : location,
                                       message, "schema"));
    };
    Names evaluated;
    if (rule.contains("allOf")) {
        for (const auto& part : rule.at("allOf"))
            check(root, part, value, path, errors, &evaluated);
    }
    if (rule.contains("type")) {
        const auto& type = rule.at("type").get_ref<const std::string&>();
        if (!matchesType(value, type)) report("TYPE", "must be " + type);
    }
    if (rule.contains("const") && rule.at("const") != value)
        report("CONST", "must be equal to constant");
    if (rule.contains("enum")) {
        const auto& allowed = rule.at("enum");
        if (std::find(allowed.begin(), allowed.end(), value) == allowed.end())
            report("ENUM", "must be equal to one of the allowed values");
    }
    if (value.is_number() && rule.contains("minimum") && value < rule.at("minimum"))
        report("MINIMUM", "must be >= " + rule.at("minimum").dump());
    if (value.is_string()) {
        const auto& s = value.get_ref<const std::string&>();
        if (rule.contains("minLength")) {
            auto chars = std::count_if(s.begin(), s.end(), [](unsigned char c) {
                return (c & 0xc0) != 0x80;
            });
            if (chars < rule.at("minLength").get<std::ptrdiff_t>())
                report("MINLENGTH", "must NOT have fewer than " + rule.at("minLength").dump() + " characters");
        }
        if (rule.contains("pattern") && !matchesPattern(s, rule.at("pattern").get<std::string>()))
            report("PATTERN", "must match pattern " + rule.at("pattern").dump());
        if (rule.contains("format")) {
            if (rule.at("format") != "date-time") throw ProtocolException("Unknown schema format");
            try { (void)timestampMs(s); }
            catch (const std::exception&) { report("FORMAT", "must match format \"date-time\""); }
        }
    }
    if (value.is_array()) {
        if (rule.contains("minItems") && value.size() < rule.at("minItems").get<std::size_t>())
            report("MINITEMS", "must NOT have fewer than " + rule.at("minItems").dump() + " items");
        if (rule.contains("items")) {
            for (std::size_t i = 0; i < value.size(); ++i)
                check(root, rule.at("items"), value.at(i), path + "/" + std::to_string(i), errors);
        }
        if (rule.value("uniqueItems", false)) {
            // v2 で重複を禁じる配列の要素はすべて文字列。
            Names seen;
            for (const auto& x : value) {
                if (x.is_string() && !seen.insert(x.get<std::string>()).second) {
                    report("UNIQUEITEMS", "must NOT have duplicate items");
                    break;
                }
            }
        }
    }
    if (!value.is_object()) return;
    if (rule.contains("required")) {
        for (const auto& r : rule.at("required")) {
            const auto& key = r.get_ref<const std::string&>();
            if (!value.contains(key))
                report("REQUIRED", "must have required property '" + key + "'", "/" + pointerToken(key));
        }
    }
    if (rule.contains("properties")) {
        for (const auto& [key, sub] : rule.at("properties").items()) {
            evaluated.insert(key);
            if (value.contains(key))
                check(root, sub, value.at(key), path + "/" + pointerToken(key), errors);
        }
    }
    if (parent) parent->insert(evaluated.begin(), evaluated.end());
    if (!rule.value("additionalProperties", true) || !rule.value("unevaluatedProperties", true)) {
        for (const auto& key : value.items()) {
            if (evaluated.contains(key.key())) continue;
            if (rule.contains("unevaluatedProperties"))
                report("UNEVALUATEDPROPERTIES", "must NOT have unevaluated properties");
            else report("ADDITIONALPROPERTIES", "must NOT have additional properties");
        }
    }
}
} // namespace

Json schemaErrors(const std::string& kind, const Json& value) {
    auto it = registry().find(kind);
    if (it == registry().end() || kind == "common")
        throw ProtocolException("Unknown schema: " + kind);
    Json errors = Json::array();
    check(it->second, it->second, value, "", errors);
    return errors;
}
} // namespace agent_protocols
