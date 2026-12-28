#include "agent_protocols.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace agent_protocols {
namespace {

[[noreturn]] void reject(const std::string& message, const std::string& code, const std::string& path) {
    throw ProtocolException(message, Json::array({protocolError(code, path, message, "semantic")}));
}

Json checkedContract(const Json& input, const std::string& message, const std::string& kind = {}) {
    Json result;
    try {
        result = parseContract(input);
    } catch (const ProtocolException& error) {
        throw ProtocolException(message, error.errors);
    }
    if (!kind.empty() && result.at("kind") != kind) throw ProtocolException(message);
    return result;
}

Json pendingGate(const Json& input, const std::string& message) {
    auto gate = checkedContract(input, "Invalid PublishGate", "PublishGate");
    if (gate.at("decision") != "pending" || gate.at("lifecycle") != "active") {
        reject(message, "GATE_NOT_PENDING", "/decision");
    }
    return gate;
}

Json option(const Json& values, const std::string& key, const Json& fallback) {
    const auto it = values.find(key);
    return it == values.end() || it->is_null() ? fallback : *it;
}

std::string clockUtc(const Json& options, const char* message = "Invalid clock value") {
    try {
        return formatUtc(option(options, "now", nullptr));
    } catch (const std::exception&) {
        throw std::invalid_argument(message);
    }
}

void revise(Json& gate, const std::string& now) {
    gate["revision"] = gate.at("revision").get<std::uint64_t>() + 1;
    gate["updatedAt"] = now;
}

}  // namespace

Json createPublishGate(const Json& acceptanceInput, const Json& capabilities, const Json& options) {
    const auto acceptance = checkedContract(acceptanceInput,
        "Acceptance schema or semantic validation failed", "Acceptance");
    if (acceptance.at("status") != "passed") {
        reject("Only a passed Acceptance can create a PublishGate", "ACCEPTANCE_NOT_PASSED", "/status");
    }
    // ID・作成時刻・承認期限の起点を同じ時刻にそろえる。
    const auto now = clockUtc(options);
    const Json clock{{"now", now}};
    const auto assessment = assessPolicy(capabilities, option(options, "riskFactors", Json::object()), clock);
    const bool automatic = assessment.at("autoApproved").get<bool>();
    const Json id = options.contains("id") ? options.at("id") : Json(createContractId("PublishGate", clock));
    Json approvals = Json::array();
    if (automatic) {
        approvals.push_back(Json{
            {"role", "policy_engine"}, {"actorId", "policy-engine"},
            {"decision", "approved"}, {"decidedAt", now}
        });
    }
    Json gate{
        {"schemaVersion", "2.0.0"},
        {"id", id},
        {"kind", "PublishGate"},
        {"lifecycle", automatic ? "final" : "active"},
        {"revision", 1},
        {"createdAt", now},
        {"updatedAt", now},
        {"acceptanceId", acceptance.at("id")},
        {"operation", "publish"},
        {"riskLevel", assessment.at("riskLevel")},
        {"requiredApprovals", assessment.at("requiredApprovals")},
        {"approvals", approvals},
        {"decision", automatic ? "approved" : "pending"}
    };
    if (assessment.contains("approvalDeadline")) gate["approvalDeadline"] = assessment.at("approvalDeadline");
    return checkedContract(gate, "Generated PublishGate failed validation");
}

Json applyApproval(const Json& gateInput, const Json& input, const Json& options) {
    auto gate = pendingGate(gateInput, "Only a pending active gate accepts approvals");
    const auto role = option(input, "role", nullptr);
    const auto& required = gate.at("requiredApprovals");
    auto& approvals = gate.at("approvals");
    if (std::find(required.begin(), required.end(), role) == required.end()) {
        reject("Approval role was not requested", "UNREQUESTED_APPROVAL_ROLE", "/role");
    }
    if (std::any_of(approvals.begin(), approvals.end(), [&](const Json& item) {
            return item.at("role") == role;
        })) {
        reject("A role cannot be decided twice", "DUPLICATE_APPROVAL_ROLE", "/role");
    }
    const auto now = clockUtc(options);
    const auto time = timestampMs(now);
    if (gate.contains("approvalDeadline") && time > timestampMs(gate.at("approvalDeadline").get<std::string>())) {
        reject("Approval deadline has expired", "APPROVAL_AFTER_DEADLINE", "/approvalDeadline");
    }
    const auto decidedAt = option(input, "decidedAt", now);
    if (decidedAt.is_string()) {
        bool future = false;
        try {
            future = timestampMs(decidedAt.get_ref<const std::string&>()) > time;
        } catch (const std::exception&) {
            // 日時の書式違反は、下の契約検証で他の入力エラーと一緒に返す。
        }
        if (future) reject("Approval time cannot be in the future", "APPROVAL_TIME_INVALID", "/decidedAt");
    }
    Json approval{{"role", role}};
    for (const char* field : {"actorId", "decision"}) {
        if (input.contains(field)) approval[field] = input.at(field);
    }
    approval["decidedAt"] = decidedAt;
    if (input.contains("reason")) approval["reason"] = input.at("reason");
    approvals.push_back(approval);
    const bool rejected = option(approval, "decision", nullptr) == "rejected";
    const bool complete = std::all_of(required.begin(), required.end(), [&](const Json& requested) {
        return std::any_of(approvals.begin(), approvals.end(), [&](const Json& item) {
            return item.at("role") == requested && option(item, "decision", nullptr) == "approved";
        });
    });
    gate["decision"] = rejected ? "rejected" : complete ? "approved" : "pending";
    gate["lifecycle"] = rejected || complete ? "final" : "active";
    revise(gate, now);
    return checkedContract(gate, "Updated PublishGate failed validation");
}

Json expireGate(const Json& gateInput, const Json& options) {
    auto gate = pendingGate(gateInput, "Only a pending active gate can expire");
    if (!gate.contains("approvalDeadline")) {
        reject("Pending gate has no deadline", "APPROVAL_DEADLINE_REQUIRED", "/approvalDeadline");
    }
    const auto now = clockUtc(options);
    if (timestampMs(now) <= timestampMs(gate.at("approvalDeadline").get<std::string>())) {
        reject("Approval deadline has not elapsed", "DEADLINE_NOT_REACHED", "/approvalDeadline");
    }
    gate["decision"] = "expired";
    gate["lifecycle"] = "frozen";
    revise(gate, now);
    return checkedContract(gate, "Expired PublishGate failed validation");
}

Json createContractEvent(const Json& contractInput, const Json& options) {
    const auto contract = checkedContract(contractInput, "Contract event data is invalid");
    const auto now = clockUtc(options, "Invalid event clock value");
    const auto& kind = contract.at("kind").get_ref<const std::string&>();
    const auto& id = contract.at("id").get_ref<const std::string&>();
    const auto revision = contract.at("revision").get<std::uint64_t>();
    auto eventId = option(options, "eventId", nullptr);
    if (eventId.is_null()) {
        const auto typedId = createContractId(kind, Json{{"now", now}});
        eventId = "event_" + typedId.substr(typedId.find('_') + 1);
    }
    const Json event{
        {"specversion", "1.0"},
        {"id", eventId},
        {"source", option(options, "source", "urn:rna4219:agent-protocols")},
        {"type", option(options, "type", "com.rna4219.agent-protocols." + kind + ".v2")},
        {"subject", option(options, "subject", id)},
        {"time", now},
        {"datacontenttype", "application/json"},
        {"data", contract},
        {"correlationid", option(options, "correlationid", id)},
        {"causationid", option(options, "causationid", id)},
        {"idempotencykey", option(options, "idempotencykey", id + ":" + std::to_string(revision))},
        {"contractrevision", revision}
    };
    try {
        return parseEvent(event);
    } catch (const ProtocolException& error) {
        throw ProtocolException("Generated CloudEvent failed validation", error.errors);
    }
}

}  // namespace agent_protocols
