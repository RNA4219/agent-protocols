#include "agent_protocols.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

namespace agent_protocols {
namespace {

Json result(const Json& input, Json errors) {
    if (errors.empty()) return {{"success", true}, {"data", input}};
    return {{"success", false}, {"errors", std::move(errors)}};
}

Json invalidInput(const Json& input, const char* code, const char* path, const char* message) {
    return result(input, Json::array({protocolError(code, path, message, "schema")}));
}

Json unwrap(Json parsed) {
    if (parsed.at("success").get<bool>()) return std::move(parsed.at("data"));
    auto& errors = parsed.at("errors");
    std::string message;
    for (const auto& error : errors) {
        if (!message.empty()) message += "; ";
        message += error.at("code").get_ref<const std::string&>() + " "
                 + error.at("path").get_ref<const std::string&>() + ": "
                 + error.at("message").get_ref<const std::string&>();
    }
    throw ProtocolException(std::move(message), std::move(errors));
}

void validateGate(const Json& gate, Json& errors) {
    const auto add = [&](const char* code, const char* path, const char* message) {
        errors.push_back(protocolError(code, path, message, "semantic"));
    };
    const auto& risk = gate.at("riskLevel");
    const auto& required = gate.at("requiredApprovals");
    const auto& decision = gate.at("decision");
    const auto& lifecycle = gate.at("lifecycle");
    const bool automatic = risk == "low" || risk == "medium";
    Json expected = Json::array();
    if (!automatic) expected = Json::array({"project_lead", "security_reviewer"});
    if (risk == "critical") expected.push_back("release_manager");
    if (required != expected) {
        add("POLICY_APPROVAL_MISMATCH", "/requiredApprovals", "requiredApprovals must exactly match risk policy");
    }

    std::set<std::string> roles, approved;
    bool rejected = false;
    for (const auto& approval : gate.at("approvals")) {
        const auto& role = approval.at("role").get_ref<const std::string&>();
        if (!roles.insert(role).second) {
            add("DUPLICATE_APPROVAL_ROLE", "/approvals", "A role may be decided only once");
        }
        if (role != "policy_engine" && std::find(required.begin(), required.end(), role) == required.end()) {
            add("UNREQUESTED_APPROVAL_ROLE", "/approvals", "Approval role was not requested");
        }
        if (approval.at("decision") == "approved") approved.insert(role);
        if (approval.at("decision") == "rejected") rejected = true;
    }
    if (!automatic && !gate.contains("approvalDeadline")) {
        add("APPROVAL_DEADLINE_REQUIRED", "/approvalDeadline", "High and critical gates require an approval deadline");
    }
    if (automatic && decision == "pending") {
        add("AUTO_APPROVAL_REQUIRED", "/decision", "Low and medium gates must be immediately approved");
    }
    if (automatic && decision == "approved" && !approved.contains("policy_engine")) {
        add("POLICY_ENGINE_APPROVAL_REQUIRED", "/approvals", "Auto-approved gates require a policy_engine approval");
    }
    if (decision == "pending" && lifecycle != "active") {
        add("GATE_LIFECYCLE_MISMATCH", "/lifecycle", "Pending gates must be active");
    }
    if ((decision == "approved" || decision == "rejected") && lifecycle != "final") {
        add("GATE_LIFECYCLE_MISMATCH", "/lifecycle", "Approved and rejected gates must be final");
    }
    if (decision == "expired" && lifecycle != "frozen") {
        add("GATE_LIFECYCLE_MISMATCH", "/lifecycle", "Expired gates must be frozen");
    }
    if (decision == "approved" && std::any_of(required.begin(), required.end(), [&](const Json& role) {
            return !approved.contains(role.get_ref<const std::string&>());
        })) {
        add("MISSING_APPROVAL", "/approvals", "Approved gates must contain every required approval");
    }
    if (decision == "approved" && rejected) {
        add("CONFLICTING_APPROVAL", "/approvals", "An approved gate cannot contain a rejection");
    }
    if (decision == "rejected" && !rejected) {
        add("REJECTION_RECORD_REQUIRED", "/approvals", "Rejected gates require a rejection record");
    }
    if (decision == "pending" && rejected) {
        add("GATE_DECISION_MISMATCH", "/decision", "A rejected approval cannot remain pending");
    }
}

void validateEvidence(const Json& evidence, Json& errors) {
    const auto add = [&](const char* code, const char* path, const char* message) {
        errors.push_back(protocolError(code, path, message, "semantic"));
    };
    if (timestampMs(evidence.at("startTime").get_ref<const std::string&>()) >
        timestampMs(evidence.at("endTime").get_ref<const std::string&>())) {
        add("EVIDENCE_TIME_ORDER", "/startTime", "startTime must not be after endTime");
    }
    if (evidence.at("createdAt") != evidence.at("updatedAt")) {
        add("EVIDENCE_IMMUTABLE_TIMESTAMP", "/updatedAt", "Evidence createdAt and updatedAt must be identical");
    }
    // 空配列も JavaScript では存在するスナップショットとして扱う。
    if (evidence.at("policyVerdict") == "manual_review_required" && !evidence.contains("approvalsSnapshot")) {
        add("EVIDENCE_APPROVAL_SNAPSHOT_REQUIRED", "/approvalsSnapshot", "Manual review Evidence requires approvalsSnapshot");
    }
    if (evidence.at("stage") == "publish" && (!evidence.contains("acceptanceId") || !evidence.contains("publishGateId"))) {
        add("EVIDENCE_PUBLISH_REFERENCES_REQUIRED", "/", "Publish Evidence requires acceptanceId and publishGateId");
    }
}

}  // namespace

Json validateContractSemantics(const Json& contract) {
    Json errors = Json::array();
    if (contract.at("kind") == "PublishGate") validateGate(contract, errors);
    if (contract.at("kind") == "Evidence") validateEvidence(contract, errors);
    return errors;
}

Json safeParseContract(const Json& input) {
    if (!input.is_object()) {
        return invalidInput(input, "SCHEMA_TYPE", "/", "Contract must be an object");
    }
    const auto kind = input.find("kind");
    if (kind == input.end() || (*kind != "IntentContract" && *kind != "TaskSeed" &&
        *kind != "Acceptance" && *kind != "PublishGate" && *kind != "Evidence")) {
        return invalidInput(input, "UNKNOWN_KIND", "/kind", "Unknown contract kind; validation is fail-closed");
    }
    auto errors = schemaErrors(kind->get_ref<const std::string&>(), input);
    if (errors.empty()) errors = validateContractSemantics(input);
    return result(input, std::move(errors));
}

Json parseContract(const Json& input) {
    return unwrap(safeParseContract(input));
}

Json safeParseEvent(const Json& input) {
    if (!input.is_object()) {
        return invalidInput(input, "SCHEMA_TYPE", "/", "CloudEvent must be an object");
    }
    auto errors = schemaErrors("CloudEvent", input);
    if (!errors.empty()) return result(input, std::move(errors));

    const auto& data = input.at("data");
    auto contract = safeParseContract(data);
    if (!contract.at("success").get<bool>()) {
        errors = std::move(contract.at("errors"));
        for (auto& error : errors) {
            auto& path = error.at("path").get_ref<std::string&>();
            path = path == "/" ? "/data" : "/data" + path;
        }
    } else {
        if (input.at("subject") != data.at("id")) {
            errors.push_back(protocolError("EVENT_SUBJECT_MISMATCH", "/subject", "subject must equal data.id", "semantic"));
        }
        if (input.at("contractrevision") != data.at("revision")) {
            errors.push_back(protocolError("EVENT_REVISION_MISMATCH", "/contractrevision",
                                           "contractrevision must equal data.revision", "semantic"));
        }
    }
    return result(input, std::move(errors));
}

Json parseEvent(const Json& input) {
    return unwrap(safeParseEvent(input));
}

}  // namespace agent_protocols
