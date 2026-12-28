#pragma once
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

namespace agent_protocols {
using Json = nlohmann::ordered_json;

struct ProtocolException : std::runtime_error {
    Json errors;
    explicit ProtocolException(std::string message, Json details = Json::array())
        : std::runtime_error(message), errors(std::move(details)) {}
};
inline Json protocolError(std::string code, std::string path, std::string message, std::string source) {
    return {{"code", code}, {"path", path}, {"message", message}, {"source", source}};
}

std::int64_t timestampMs(const std::string&);
std::string formatUtc(const Json& value = nullptr);
std::string sha256(const std::string&);
std::string createContractId(const std::string& kind, const Json& options = Json::object());
std::string createDeterministicContractId(const std::string& kind, const std::string& key,
                                          const std::string& createdAt);
bool isContractIdForKind(const Json& value, const std::string& kind);

Json schemaErrors(const std::string& kind, const Json& value);
Json validateContractSemantics(const Json&);
Json safeParseContract(const Json&);
Json parseContract(const Json&);
Json safeParseEvent(const Json&);
Json parseEvent(const Json&);
Json validateContractGraph(const Json& inputs);
Json validateTransition(const Json& previous, const Json& next);

Json deriveGenerationPolicy(const Json& capabilities);
std::string deriveRiskLevel(const Json& capabilities, const Json& factors = Json::object());
Json assessPolicy(const Json& capabilities, const Json& factors = Json::object(),
                  const Json& options = Json::object());
Json createPublishGate(const Json& acceptance, const Json& capabilities,
                       const Json& options = Json::object());
Json applyApproval(const Json& gate, const Json& input, const Json& options = Json::object());
Json expireGate(const Json& gate, const Json& options = Json::object());
Json createContractEvent(const Json& contract, const Json& options = Json::object());
Json migrateV1(const std::filesystem::path& inputPath, const std::string& ns,
               const std::filesystem::path& outputDirectory);
} // namespace agent_protocols
