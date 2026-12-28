#include "agent_protocols.hpp"

#include <set>
#include <stdexcept>
#include <string>

namespace agent_protocols {
namespace {

using Capabilities = std::set<std::string>;

[[noreturn]] void invalidCapability() {
    throw ProtocolException("Unknown or duplicate capability", Json::array({
        protocolError("UNKNOWN_CAPABILITY", "/capabilities",
                      "Capabilities must be known and unique", "semantic")
    }));
}

Capabilities checkedCapabilities(const Json& input) {
    static const Capabilities known{
        "read_repo", "write_repo", "install_deps", "network_access", "read_secrets", "publish_release"
    };
    if (!input.is_array()) invalidCapability();
    Capabilities names;
    for (const auto& item : input) {
        if (!item.is_string()) invalidCapability();
        const auto& name = item.get_ref<const std::string&>();
        if (!known.contains(name) || !names.insert(name).second) invalidCapability();
    }
    return names;
}

bool needsSecurityReview(const Capabilities& names) {
    return names.contains("install_deps") || names.contains("network_access") || names.contains("read_secrets");
}

}  // namespace

Json deriveGenerationPolicy(const Json& capabilities) {
    const auto names = checkedCapabilities(capabilities);
    const bool safe = names.contains("read_repo") &&
        (names.size() == 1 || (names.size() == 2 && names.contains("write_repo")));
    const bool security = needsSecurityReview(names);
    const bool release = names.contains("publish_release");
    Json approvals = Json::array();
    if (security || release) approvals.push_back("project_lead");
    if (security) approvals.push_back("security_reviewer");
    if (release) approvals.push_back("release_manager");
    return {{"auto_activate", safe}, {"requiredActivationApprovals", approvals}};
}

std::string deriveRiskLevel(const Json& capabilities, const Json& factors) {
    const auto names = checkedCapabilities(capabilities);
    if (factors.value("productionDataAccess", false) || factors.value("externalSecretTransmission", false) ||
        factors.value("legalConcern", false) || factors.value("rollbackImpossible", false)) {
        return "critical";
    }
    if (needsSecurityReview(names) || names.contains("publish_release")) return "high";
    return names.contains("write_repo") ? "medium" : "low";
}

Json assessPolicy(const Json& capabilities, const Json& factors, const Json& options) {
    const auto risk = deriveRiskLevel(capabilities, factors);
    Json approvals = Json::array();
    if (risk == "high" || risk == "critical") {
        approvals = Json::array({"project_lead", "security_reviewer"});
        if (risk == "critical") approvals.push_back("release_manager");
    }
    Json assessment{
        {"riskLevel", risk},
        {"requiresApproval", !approvals.empty()},
        {"requiredApprovals", approvals},
        {"autoApproved", approvals.empty()}
    };
    if (!approvals.empty()) {
        const auto hours = risk == "critical" ? 48 : 24;
        try {
            const auto now = timestampMs(formatUtc(options.value("now", Json(nullptr))));
            assessment["approvalDeadline"] = formatUtc(Json(now + hours * 3'600'000LL));
        } catch (const std::exception&) {
            throw std::invalid_argument("Invalid policy clock value");
        }
    }
    return assessment;
}

}  // namespace agent_protocols
