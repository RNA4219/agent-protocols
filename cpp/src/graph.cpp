#include "agent_protocols.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace agent_protocols {
namespace {

Json summary(Json errors) {
    const bool valid = errors.empty();
    return {{"valid", valid}, {"success", valid}, {"errors", std::move(errors)}};
}

const std::string& text(const Json& item, const char* key) {
    return item.at(key).get_ref<const std::string&>();
}

bool allowed(bool gate, std::string_view from, std::string_view to) {
    if (from == to) return true;
    if (from == "active") return to == "frozen" || to == "final" || to == "revoked";
    if (from == "frozen") return to == "active" || to == "final" || to == "revoked" || to == "archived";
    if (from == "final") return (!gate && to == "superseded") || to == "revoked" || to == "archived";
    if (from == "revoked") return to == "archived";
    if (gate) return false;
    if (from == "draft") return to == "active" || to == "frozen" || to == "revoked" || to == "archived";
    if (from == "superseded") return to == "archived";
    return false;
}

bool validContract(const Json& input, Json& errors) {
    auto result = safeParseContract(input);
    if (result.at("success").get<bool>()) return true;
    for (auto& error : result.at("errors")) errors.push_back(std::move(error));
    return false;
}

// 入力は検査中に変更しない。重複 ID は TypeScript の Map と同じく最後の要素を参照する。
using Index = std::unordered_map<std::string_view, const Json*>;

const Json* lookup(const Index& index, const Json& item, const char* field) {
    const auto found = index.find(text(item, field));
    return found == index.end() ? nullptr : found->second;
}

const Json* reference(const Index& index, const Json& item, const std::string& field,
                      const std::string& kind, Json& errors) {
    const auto* target = lookup(index, item, field.c_str());
    if (!target) {
        errors.push_back(protocolError("REFERENCE_NOT_FOUND", "/" + field,
                                       "Referenced " + kind + " was not found", "reference"));
    } else if (target->at("kind") != kind) {
        errors.push_back(protocolError("REFERENCE_KIND_MISMATCH", "/" + field,
                                       field + " must reference " + kind, "reference"));
    } else {
        return target;
    }
    return nullptr;
}

void checkPublication(const Index& index, const Json& evidence, Json& errors) {
    const auto add = [&](const char* code, const char* path, const char* message) {
        errors.push_back(protocolError(code, path, message, "reference"));
    };
    const auto* acceptance = lookup(index, evidence, "acceptanceId");
    const auto* gate = lookup(index, evidence, "publishGateId");
    const bool hasAcceptance = acceptance && acceptance->at("kind") == "Acceptance";
    const bool hasGate = gate && gate->at("kind") == "PublishGate";
    if (!hasAcceptance) {
        add("REFERENCE_NOT_FOUND", "/acceptanceId", "Publish Evidence must reference Acceptance");
    }
    if (!hasGate) {
        add("REFERENCE_NOT_FOUND", "/publishGateId", "Publish Evidence must reference PublishGate");
    }
    if (hasAcceptance && acceptance->at("taskSeedId") != evidence.at("taskSeedId")) {
        add("REFERENCE_CHAIN_MISMATCH", "/acceptanceId", "Acceptance must reference Evidence.taskSeedId");
    }
    if (!hasGate) return;
    if (gate->at("acceptanceId") != evidence.at("acceptanceId")) {
        add("REFERENCE_CHAIN_MISMATCH", "/publishGateId", "PublishGate must reference Evidence.acceptanceId");
    }
    const auto& risk = gate->at("riskLevel");
    const auto snapshot = evidence.find("approvalsSnapshot");
    if ((risk == "high" || risk == "critical") && snapshot == evidence.end()) {
        add("APPROVAL_SNAPSHOT_REQUIRED", "/approvalsSnapshot", "Manual approval PublishGate requires approvalsSnapshot");
    }
    // ordered_json の比較は承認配列と各レコードのプロパティ順を保持する。
    if (snapshot != evidence.end() && gate->at("approvals") != *snapshot) {
        add("APPROVAL_SNAPSHOT_MISMATCH", "/approvalsSnapshot", "Evidence approvalsSnapshot must exactly match PublishGate approvals");
    }
}

}  // namespace

Json validateTransition(const Json& previous, const Json& next) {
    Json errors = Json::array();
    const bool previousValid = validContract(previous, errors);
    const bool nextValid = validContract(next, errors);
    if (!previousValid || !nextValid) return summary(std::move(errors));

    const auto add = [&](const char* code, const char* path, const char* message) {
        errors.push_back(protocolError(code, path, message, "semantic"));
    };
    const auto& kind = previous.at("kind");
    if (kind != next.at("kind") || previous.at("id") != next.at("id")) {
        add("TRANSITION_IDENTITY", "/", "A transition must keep kind and id unchanged");
        return summary(std::move(errors));
    }
    if (kind == "Evidence") {
        add("EVIDENCE_IMMUTABLE", "/", "Evidence cannot be updated");
        return summary(std::move(errors));
    }
    if (next.at("revision").get<double>() != previous.at("revision").get<double>() + 1) {
        add("REVISION_MISMATCH", "/revision", "revision must increase by exactly one");
    }
    if (next.at("createdAt") != previous.at("createdAt")) {
        add("CREATED_AT_IMMUTABLE", "/createdAt", "createdAt cannot change");
    }
    if (timestampMs(text(next, "updatedAt")) < timestampMs(text(previous, "updatedAt"))) {
        add("UPDATED_AT_ORDER", "/updatedAt", "updatedAt cannot move backwards");
    }
    // ゲートの決定と状態の組み合わせは両方の safeParseContract で検査済み。
    if (!allowed(kind == "PublishGate", text(previous, "lifecycle"), text(next, "lifecycle"))) {
        add("ILLEGAL_TRANSITION", "/lifecycle", "Lifecycle transition is not allowed for this kind");
    }
    const char* field = nullptr;
    if (kind == "TaskSeed") field = "intentId";
    if (kind == "Acceptance") field = "taskSeedId";
    if (kind == "PublishGate") field = "acceptanceId";
    if (field && previous.at(field) != next.at(field)) {
        errors.push_back(protocolError("REFERENCE_IMMUTABLE", std::string("/") + field,
                                       "Contract references cannot change during a transition", "reference"));
    }
    return summary(std::move(errors));
}

Json validateContractGraph(const Json& inputs) {
    Json errors = Json::array();
    if (!inputs.is_array()) {
        errors.push_back(protocolError("SCHEMA_TYPE", "/", "Contracts must be an array", "schema"));
        return summary(std::move(errors));
    }
    Index index;
    std::vector<const Json*> contracts;
    for (const auto& input : inputs) {
        if (validContract(input, errors)) {
            contracts.push_back(&input);
            index.insert_or_assign(text(input, "id"), &input);
        }
    }
    // スキーマ違反と意味上のエラーをすべて集めてから、有効な契約同士の参照を調べる。
    for (const auto* item : contracts) {
        const auto& kind = item->at("kind");
        if (kind == "TaskSeed") {
            const auto* target = reference(index, *item, "intentId", "IntentContract", errors);
            if (target && target->at("requestedCapabilities") != item->at("requestedCapabilitiesSnapshot")) {
                errors.push_back(protocolError("CAPABILITY_SNAPSHOT_MISMATCH", "/requestedCapabilitiesSnapshot",
                                               "TaskSeed capability snapshot must match IntentContract", "reference"));
            }
        } else if (kind == "Acceptance") {
            reference(index, *item, "taskSeedId", "TaskSeed", errors);
        } else if (kind == "PublishGate") {
            const auto* target = reference(index, *item, "acceptanceId", "Acceptance", errors);
            if (target && target->at("status") != "passed") {
                errors.push_back(protocolError("ACCEPTANCE_NOT_PASSED", "/acceptanceId",
                                               "PublishGate requires a passed Acceptance", "reference"));
            }
        } else if (kind == "Evidence") {
            reference(index, *item, "taskSeedId", "TaskSeed", errors);
            if (item->at("stage") == "publish") checkPublication(index, *item, errors);
        }
    }
    return summary(std::move(errors));
}

}  // namespace agent_protocols
