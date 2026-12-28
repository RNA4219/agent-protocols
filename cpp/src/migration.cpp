#include "agent_protocols.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace agent_protocols {
namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;
using IdMap = std::unordered_map<string, string>;

const std::unordered_map<string, string> prefixes{
    {"IntentContract", "IC-"}, {"TaskSeed", "TS-"}, {"Acceptance", "AC-"},
    {"PublishGate", "PG-"}, {"Evidence", "EV-"},
};
const std::unordered_map<string, string> states{
    {"Draft", "draft"}, {"Active", "active"}, {"Frozen", "frozen"}, {"Published", "final"},
    {"Superseded", "superseded"}, {"Revoked", "revoked"}, {"Archived", "archived"},
};

[[noreturn]] void fail(const string& code, const string& path, const string& message) {
    throw ProtocolException(message, Json::array({protocolError(code, path, message, "schema")}));
}

const Json& field(const Json& obj, const char* key) {
    static const Json missing = nullptr;
    const auto it = obj.find(key);
    return it == obj.end() ? missing : *it;
}

string text(const Json& value) {
    return value.is_string() ? value.get<string>() : "";
}

// v1 は一部の項目だけを JavaScript の String(value) で文字列化する。
string asString(const Json& value) {
    if (value.is_string()) return value.get<string>();
    if (value.is_object()) return "[object Object]";
    if (value.is_array()) {
        string joined;
        for (size_t i = 0; i < value.size(); ++i) {
            if (i) joined += ',';
            if (!value[i].is_null()) joined += asString(value[i]);
        }
        return joined;
    }
    auto result = value.dump();
    if (value.is_number_float() && result.ends_with(".0")) result.resize(result.size() - 2);
    return result;
}

bool oneOf(const Json& value, std::initializer_list<string_view> names) {
    const auto name = asString(value);
    return std::find(names.begin(), names.end(), name) != names.end();
}

Json parseInput(const fs::path& input) {
    if (!input.is_absolute()) fail("INPUT_PATH_NOT_ABSOLUTE", "/", "Input path must be absolute");
    if (!fs::exists(input)) fail("INPUT_NOT_FOUND", "/", "Input file does not exist");
    std::ifstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(input, std::ios::binary);
    string raw(std::istreambuf_iterator<char>{file}, {});
    constexpr auto spaces = " \t\n\r\f\v";
    if (raw.starts_with("\xef\xbb\xbf")) raw.erase(0, 3);
    const auto first = raw.find_first_not_of(spaces);
    if (first == string::npos) fail("INPUT_EMPTY", "/", "Input file is empty");
    raw.erase(raw.find_last_not_of(spaces) + 1);
    raw.erase(0, first);
    auto parsed = Json::parse(raw, nullptr, false);
    if (parsed.is_object()) {
        Json records = Json::array();
        records.push_back(std::move(parsed));
        return records;
    }
    if (parsed.is_array() && std::all_of(parsed.begin(), parsed.end(),
                                        [](const Json& row) { return row.is_object(); })) {
        return parsed;
    }
    Json records = Json::array();
    std::istringstream lines(std::move(raw));
    string line;
    size_t lineNo = 0;
    while (std::getline(lines, line)) {
        ++lineNo;
        if (line.find_first_not_of(spaces) == string::npos) continue;
        const string path = "/line/" + std::to_string(lineNo);
        auto row = Json::parse(line, nullptr, false);
        if (row.is_discarded()) fail("INPUT_JSON_INVALID", path, "Invalid JSON or JSONL input");
        if (!row.is_object()) fail("INPUT_RECORD_INVALID", path, "JSONL record must be an object");
        records.push_back(std::move(row));
    }
    if (records.empty()) fail("INPUT_EMPTY", "/", "Input contains no records");
    return records;
}

void checkApprovals(const Json& values, const string& path) {
    for (size_t i = 0; i < values.size(); ++i) {
        const auto& item = values[i];
        const auto here = path + "/" + std::to_string(i);
        if (!item.is_object()) fail("V1_APPROVAL_INVALID", here, "Approval record must be an object");
        if (!oneOf(field(item, "role"), {"project_lead", "security_reviewer", "release_manager", "policy_engine", "admin"}))
            fail("UNKNOWN_ROLE", here + "/role", "Unknown approval role");
        if (!oneOf(field(item, "decision"), {"approved", "rejected"}))
            fail("V1_APPROVAL_INVALID", here + "/decision", "Invalid approval decision");
        if (!field(item, "actorId").is_string() || !field(item, "decidedAt").is_string())
            fail("V1_APPROVAL_INVALID", here, "Approval actorId and decidedAt are required");
    }
}

void validateV1(const Json& row, size_t index) {
    const string path = "/contracts/" + std::to_string(index);
    const auto kind = text(field(row, "kind"));
    if (!prefixes.contains(kind)) fail("UNKNOWN_KIND", path + "/kind", "Unknown v1 contract kind");
    if (field(row, "schemaVersion") != "1.0.0")
        fail("V1_SCHEMA_VERSION", path + "/schemaVersion", "Input must be a v1 contract");
    const auto& prefix = prefixes.at(kind);
    const auto id = text(field(row, "id"));
    if (!id.starts_with(prefix) || id.size() < prefix.size() + 3 ||
        id.find_first_not_of("0123456789", prefix.size()) != string::npos)
        fail("V1_ID_INVALID", path + "/id", "Invalid v1 contract id");
    if (!states.contains(text(field(row, "state"))))
        fail("V1_STATE_INVALID", path + "/state", "Invalid v1 state");
    const auto& version = field(row, "version");
    if (!version.is_number() || version < 1 || std::trunc(version.get<double>()) != version.get<double>())
        fail("V1_VERSION_INVALID", path + "/version", "Invalid v1 version");
    for (auto key : {"createdAt", "updatedAt"}) {
        const auto& timestamp = field(row, key);
        if (timestamp.is_string()) {
            try {
                formatUtc(timestamp);
                continue;
            } catch (const std::exception&) {
                // 共通の日付パーサーの失敗を v1 のエラー位置へ変換する。
            }
        }
        fail("V1_TIMESTAMP_INVALID", path + "/" + key, string("Invalid ") + key);
    }
    auto checkCapabilities = [&](const char* key, bool required) {
        const auto& caps = field(row, key);
        if (!caps.is_array() || (required && caps.empty()) ||
            !std::all_of(caps.begin(), caps.end(), [](const Json& cap) {
                return oneOf(cap, {"read_repo", "write_repo", "install_deps", "network_access",
                                   "read_secrets", "publish_release"});
            }))
            fail("UNKNOWN_CAPABILITY", path + "/" + key, "Unknown capability");
    };
    if (kind == "IntentContract") {
        if (!field(row, "intent").is_string() || !field(row, "creator").is_string())
            fail("V1_FIELD_REQUIRED", path, "IntentContract fields are incomplete");
        checkCapabilities("requestedCapabilities", true);
    } else if (kind == "TaskSeed") {
        if (!field(row, "intentId").is_string() || !field(row, "description").is_string() ||
            !field(row, "executionPlan").is_array())
            fail("V1_FIELD_REQUIRED", path, "TaskSeed fields are incomplete");
        checkCapabilities("requestedCapabilitiesSnapshot", false);
    } else if (kind == "Acceptance") {
        if (!field(row, "taskSeedId").is_string() || !oneOf(field(row, "status"), {"pending", "passed", "failed", "blocked"}))
            fail("V1_FIELD_REQUIRED", path, "Acceptance fields are incomplete");
    } else if (kind == "PublishGate") {
        if (!field(row, "entityId").is_string() || field(row, "action") != "publish" ||
            !oneOf(field(row, "riskLevel"), {"low", "medium", "high", "critical"}))
            fail("V1_FIELD_REQUIRED", path, "PublishGate v1 fields are incomplete");
        if (!field(row, "approvals").is_array() || !field(row, "requiredApprovals").is_array())
            fail("V1_FIELD_REQUIRED", path, "PublishGate approvals are incomplete");
        checkApprovals(row.at("approvals"), path + "/approvals");
    } else {
        if (!field(row, "taskSeedId").is_string() || !field(row, "actor").is_string())
            fail("V1_FIELD_REQUIRED", path, "Evidence fields are incomplete");
        if (field(row, "approvalsSnapshot").is_array())
            checkApprovals(row.at("approvalsSnapshot"), path + "/approvalsSnapshot");
    }
}

Json normalizeHash(const Json& value, const char* algorithm) {
    if (field(value, "algorithm").is_string() && field(value, "value").is_string())
        return {{"algorithm", value.at("algorithm")}, {"value", value.at("value")}};
    if (text(value).empty()) fail("V1_HASH_INVALID", "/", "Commit/hash value is required");
    return {{"algorithm", algorithm}, {"value", value}};
}

Json normalizeApprovals(const Json& items) {
    Json result = Json::array();
    for (const auto& item : items) {
        Json normalized = Json::object();
        for (auto key : {"role", "actorId", "decision", "decidedAt", "reason"}) {
            if (item.contains(key)) normalized[key] = asString(item.at(key));
        }
        result.push_back(std::move(normalized));
    }
    return result;
}

void normalizeEvidence(Json& out, const Json& row) {
    for (auto key : {"baseCommit", "headCommit"}) out[key] = normalizeHash(field(row, key), "git");
    for (auto key : {"inputHash", "outputHash"}) out[key] = normalizeHash(field(row, key), "sha256");
    auto known = [](const Json& obj, const char* key) -> Json {
        const auto& value = field(obj, key);
        return value.is_null() ? Json("unknown") : value;
    };
    const auto& model = field(row, "model");
    out["model"] = {{"name", asString(known(model, "name"))},
                    {"version", asString(known(model, "version"))},
                    {"parametersHash", normalizeHash(known(model, "parametersHash"), "sha256")}};
    out["tools"] = Json::array();
    if (field(row, "tools").is_array()) {
        for (const auto& tool : row.at("tools"))
            out["tools"].push_back(tool.is_string() ? Json{{"name", tool}} : tool);
    }
    const auto& env = field(row, "environment");
    out["environment"] = {{"os", asString(known(env, "os"))},
                          {"runtime", asString(known(env, "runtime"))},
                          {"containerImageDigest", normalizeHash(known(env, "containerImageDigest"), "sha256")},
                          {"lockfileHash", normalizeHash(known(env, "lockfileHash"), "sha256")}};
    if (field(row, "approvalsSnapshot").is_array())
        out["approvalsSnapshot"] = normalizeApprovals(row.at("approvalsSnapshot"));
    else
        out.erase("approvalsSnapshot");
    out["diffHash"] = normalizeHash(field(row, "diffHash"), "sha256");
}

Json transform(const Json& row, const IdMap& ids) {
    const auto kind = text(row.at("kind"));
    Json out = row;
    out["schemaVersion"] = "2.0.0";
    out["id"] = ids.at(text(row.at("id")));
    out["lifecycle"] = states.at(text(row.at("state")));
    out["revision"] = kind == "Evidence" ? Json(1) : row.at("version");
    if (kind == "Evidence") out["updatedAt"] = row.at("createdAt");
    out.erase("state");
    out.erase("version");

    auto resolve = [&](const char* source, const char* target) {
        if (!row.contains(source)) return;
        const auto it = ids.find(text(row.at(source)));
        if (it == ids.end()) fail("REFERENCE_NOT_FOUND", string("/") + source, "Referenced v1 id was not found");
        out[target] = it->second;
    };
    if (kind == "TaskSeed") resolve("intentId", "intentId");
    if (kind == "Acceptance") resolve("taskSeedId", "taskSeedId");
    if (kind == "PublishGate") {
        resolve("entityId", "acceptanceId");
        out["operation"] = "publish";
        if (row.contains("finalDecision")) out["decision"] = row.at("finalDecision");
        else out.erase("decision");
        for (auto key : {"entityId", "action", "finalDecision"}) out.erase(key);
    }
    if (kind == "Evidence") {
        if (!field(row, "stage").is_string()) out["stage"] = "execution";
        for (auto key : {"taskSeedId", "acceptanceId", "publishGateId"}) resolve(key, key);
        normalizeEvidence(out, row);
    }
    if (field(row, "approvals").is_array()) out["approvals"] = normalizeApprovals(row.at("approvals"));
    return out;
}

void requireNewDirectory(const fs::path& output) {
    if (fs::exists(fs::symlink_status(output)))
        fail("OUTPUT_EXISTS", "/", "Output directory already exists and will not be overwritten");
}

void writeFile(const fs::path& file, const string& bytes) {
    std::ofstream stream;
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.open(file, std::ios::binary);
    stream << bytes;
    stream.close();
}
} // namespace

Json migrateV1(const fs::path& inputPath, const string& ns, const fs::path& outputDirectory) {
    if (ns.empty() || ns.find_first_of("\r\n") != string::npos)
        fail("NAMESPACE_INVALID", "/namespace", "Namespace must be a non-empty single line");
    if (!outputDirectory.is_absolute())
        fail("OUTPUT_PATH_NOT_ABSOLUTE", "/", "Output directory must be absolute");
    const auto output = outputDirectory.has_filename() ? outputDirectory : outputDirectory.parent_path();
    requireNewDirectory(output);
    auto records = parseInput(inputPath);
    for (size_t i = 0; i < records.size(); ++i) validateV1(records[i], i);

    // 前方参照に対応するため、変換に先立って全レコードの ID を確定する。
    IdMap ids;
    std::unordered_set<string> issued;
    Json orderedIds = Json::object();
    for (const auto& row : records) {
        const auto kind = text(row.at("kind"));
        const auto oldId = text(row.at("id"));
        const auto created = text(row.at("createdAt"));
        const auto id = createDeterministicContractId(kind, created + ns + kind + oldId, created);
        if (!ids.emplace(oldId, id).second || !issued.insert(id).second)
            fail("ID_COLLISION", "/id", "ID collision during migration");
        orderedIds[oldId] = id;
    }
    for (auto& row : records) row = transform(row, ids);
    for (size_t i = 0; i < records.size(); ++i) {
        auto result = safeParseContract(records[i]);
        if (!result.at("success").get<bool>()) {
            for (auto& error : result.at("errors"))
                error["path"] = "/contracts/" + std::to_string(i) + text(error.at("path"));
            throw ProtocolException("Migrated contract failed v2 validation", result.at("errors"));
        }
        records[i] = std::move(result.at("data"));
    }
    const auto graph = validateContractGraph(records);
    if (!graph.at("valid").get<bool>())
        throw ProtocolException("Migrated contract graph has unresolved references", graph.at("errors"));

    const auto pathBytes = inputPath.u8string();
    const string input(reinterpret_cast<const char*>(pathBytes.data()), pathBytes.size());
    const Json report{{"success", true}, {"schemaVersion", "2.0.0"}, {"namespace", ns},
                      {"inputPath", input}, {"contractCount", records.size()}, {"migratedAt", formatUtc()}};
    fs::create_directories(output.parent_path());
    auto prefix = output;
    prefix += ".tmp-" + sha256(input + ns).substr(0, 12);
    // 先行実行の作業領域は消さず、この実行で確保した領域だけを後始末する。
    auto temp = prefix;
    for (size_t attempt = 1; !fs::create_directory(temp); ++attempt) {
        temp = prefix;
        temp += "-" + std::to_string(attempt);
    }
    try {
        std::ofstream data;
        data.exceptions(std::ios::badbit | std::ios::failbit);
        data.open(temp / "contracts.v2.jsonl", std::ios::binary);
        for (const auto& row : records) data << row.dump() << '\n';
        if (records.empty()) data << '\n';
        data.close();
        writeFile(temp / "id-map.json", orderedIds.dump(2) + "\n");
        writeFile(temp / "migration-report.json", report.dump(2) + "\n");
        requireNewDirectory(output);
        fs::rename(temp, output);
    } catch (...) {
        std::error_code unused;
        fs::remove_all(temp, unused);
        throw;
    }
    return report;
}
} // namespace agent_protocols
