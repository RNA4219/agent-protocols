#include "agent_protocols.hpp"

#include <fstream>
#include <iostream>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace agent_protocols;

std::string utf8(const fs::path& p) {
    const auto bytes = p.u8string();
    return {bytes.begin(), bytes.end()};
}

Json invoke(const Json& request) {
    const auto method = request.at("method").get<std::string>();
    const auto& a = request.at("args");
    if (!a.is_array()) throw ProtocolException("args must be an array");
    const auto options = [&](std::size_t i) -> Json {
        return i < a.size() ? a.at(i) : Json::object();
    };
    if (method == "formatUtc") return formatUtc(a.empty() ? Json(nullptr) : a.at(0));
    if (method == "createContractId") return createContractId(a.at(0), options(1));
    if (method == "createDeterministicContractId")
        return createDeterministicContractId(a.at(0), a.at(1), a.at(2));
    if (method == "isContractIdForKind") return isContractIdForKind(a.at(0), a.at(1));
    if (method == "safeParseContract") return safeParseContract(a.at(0));
    if (method == "parseContract") return parseContract(a.at(0));
    if (method == "safeParseEvent") return safeParseEvent(a.at(0));
    if (method == "parseEvent") return parseEvent(a.at(0));
    if (method == "validateContractSemantics") return validateContractSemantics(a.at(0));
    if (method == "validateContractGraph") return validateContractGraph(a.at(0));
    if (method == "validateTransition") return validateTransition(a.at(0), a.at(1));
    if (method == "deriveGenerationPolicy") return deriveGenerationPolicy(a.at(0));
    if (method == "deriveRiskLevel") return deriveRiskLevel(a.at(0), options(1));
    if (method == "assessPolicy") return assessPolicy(a.at(0), options(1), options(2));
    if (method == "createPublishGate") return createPublishGate(a.at(0), a.at(1), options(2));
    if (method == "applyApproval") return applyApproval(a.at(0), a.at(1), options(2));
    if (method == "expireGate") return expireGate(a.at(0), options(1));
    if (method == "createContractEvent") return createContractEvent(a.at(0), options(1));
    throw ProtocolException("Unknown method: " + method);
}

int run(const std::vector<fs::path>& args) {
    if (args.size() == 2 && args[1] == "invoke") {
        const auto calls = Json::parse(std::cin);
        if (!calls.is_array()) throw ProtocolException("Expected a JSON array");
        auto output = Json::array();
        for (const auto& call : calls) {
            try {
                output.push_back({{"ok", true}, {"result", invoke(call)}});
            } catch (const ProtocolException& e) {
                output.push_back({{"ok", false}, {"message", e.what()}, {"errors", e.errors}});
            } catch (const std::exception& e) {
                output.push_back({{"ok", false}, {"message", e.what()}, {"errors", Json::array()}});
            }
        }
        std::cout << output.dump() << '\n';
        return 0;
    }
    if (args.size() == 3 && (args[1] == "validate" || args[1] == "validate-event")) {
        std::ifstream stream(args[2], std::ios::binary);
        if (!stream) throw ProtocolException("Cannot read input file");
        auto input = Json::parse(stream);
        auto result = args[1] == "validate" ? safeParseContract(input) : safeParseEvent(input);
        std::cout << result.dump() << '\n';
        return result.at("success").get<bool>() ? 0 : 1;
    }
    if (args.size() >= 3 && args[1] == "migrate-v1") {
        std::string ns;
        fs::path out;
        for (std::size_t i = 3; i < args.size(); i += 2) {
            if (i + 1 == args.size()) throw ProtocolException("Missing option value");
            if (args[i] == "--namespace") ns = utf8(args[i + 1]);
            else if (args[i] == "--out") out = args[i + 1];
            else throw ProtocolException("Unknown argument: " + utf8(args[i]));
        }
        if (!args[2].empty() && !ns.empty() && !out.empty()) {
            auto report = migrateV1(args[2], ns, out);
            std::cout << report.dump() << '\n';
            return 0;
        }
    }
    throw ProtocolException("Usage: agent-protocols migrate-v1 <absolute-input> --namespace <name> --out <absolute-output>");
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        return run(std::vector<std::filesystem::path>(argv, argv + argc));
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
