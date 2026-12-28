#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "agent_protocols.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

namespace agent_protocols {
namespace {

using Random = std::array<unsigned char, 10>;
using Digest = std::array<unsigned char, 32>;
constexpr std::string_view alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr std::int64_t dateLimit = 8'640'000'000'000'000LL;
constexpr std::int64_t dayMs = 86'400'000;
constexpr int cycleDays = 146097; // グレゴリオ暦の400年

[[noreturn]] void badTime() {
    throw ProtocolException("Invalid ULID timestamp");
}

bool knownKind(std::string_view kind) {
    return kind == "IntentContract" || kind == "TaskSeed" || kind == "Acceptance" ||
           kind == "PublishGate" || kind == "Evidence";
}

Digest digestOf(const std::string& input) {
    Digest out{};
#ifdef _WIN32
    struct Handles {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        ~Handles() {
            if (hash) BCryptDestroyHash(hash);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } handles;
    if (BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        BCryptCreateHash(handles.algorithm, &handles.hash, nullptr, 0, nullptr, 0, 0) < 0) {
        throw ProtocolException("SHA-256 initialization failed");
    }
    for (std::size_t pos = 0; pos < input.size();) {
        const auto size = static_cast<ULONG>(std::min<std::size_t>(
            input.size() - pos, std::numeric_limits<ULONG>::max()));
        auto* bytes = reinterpret_cast<PUCHAR>(const_cast<char*>(input.data() + pos));
        if (BCryptHashData(handles.hash, bytes, size, 0) < 0) throw ProtocolException("SHA-256 failed");
        pos += size;
    }
    if (BCryptFinishHash(handles.hash, out.data(), static_cast<ULONG>(out.size()), 0) < 0) {
        throw ProtocolException("SHA-256 failed");
    }
#else
    unsigned int size = 0;
    if (EVP_Digest(input.data(), input.size(), out.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != out.size()) throw ProtocolException("SHA-256 failed");
#endif
    return out;
}

Random randomBytes(const Json& options) {
    Random bytes{};
    if (options.contains("random") && !options.at("random").is_null()) {
        const auto& source = options.at("random");
        const char* error = "ULID random component must be 10 bytes";
        if (!source.is_array() || source.size() != bytes.size()) throw ProtocolException(error);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            if (!source[i].is_number()) throw ProtocolException(error);
            const auto v = source[i].get<double>();
            if (!(v >= 0 && v <= 255 && std::trunc(v) == v)) throw ProtocolException(error);
            bytes[i] = static_cast<unsigned char>(v);
        }
        return bytes;
    }
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
#else
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
#endif
        throw ProtocolException("Secure random generation failed");
    return bytes;
}

std::string encode(const std::string& kind, std::int64_t ms, const Random& bytes) {
    std::string id = kind + "_" + std::string(10, '0');
    auto timestamp = static_cast<std::uint64_t>(ms);
    for (std::size_t i = id.size(); i > kind.size() + 1; timestamp >>= 5) {
        id[--i] = alphabet[timestamp & 31];
    }
    // 80ビットの乱数を上位ビットから5ビットずつ出力する。
    unsigned int buffer = 0, bits = 0;
    for (auto byte : bytes) {
        buffer = (buffer << 8) | byte;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            id += alphabet[(buffer >> bits) & 31];
        }
    }
    return id;
}

std::int64_t asDate(const Json& value) {
    using namespace std::chrono;
    if (value.is_null()) {
        return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    }
    if (value.is_number()) {
        const auto n = value.get<double>();
        if (!std::isfinite(n) || std::abs(n) > dateLimit) badTime();
        return static_cast<std::int64_t>(n);
    }
    if (!value.is_string()) badTime();
    const auto& s = value.get_ref<const std::string&>();
    if (s.size() == 10) return timestampMs(s + "T00:00:00Z");
    return timestampMs(s);
}

} // namespace

std::int64_t timestampMs(const std::string& value) {
    using namespace std::chrono;
    std::string_view s(value);
    const auto take = [&](char c) {
        if (!s.starts_with(c)) return false;
        s.remove_prefix(1);
        return true;
    };
    const auto digit = [&] { return !s.empty() && s.front() >= '0' && s.front() <= '9'; };
    const auto number = [&](int count) {
        int n = 0;
        while (count-- > 0) {
            if (!digit()) badTime();
            n = n * 10 + (s.front() - '0');
            s.remove_prefix(1);
        }
        return n;
    };

    const bool negative = take('-');
    const bool expanded = negative || take('+');
    const int y = number(expanded ? 6 : 4) * (negative ? -1 : 1);
    if ((negative && y == 0) || !take('-')) badTime();
    const int m = number(2);
    if (!take('-')) badTime();
    const int d = number(2);
    // chrono::year の表現範囲を超える拡張年は400年周期で補正する。
    const year_month_day date = year{y % 400} / m / d;
    if (!date.ok() || !(take('T') || take('t') || take(' '))) badTime();
    const int hour = number(2);
    if (!take(':')) badTime();
    const int minute = number(2);
    if (!take(':')) badTime();
    const int second = number(2);
    if (hour > 23 || minute > 59 || second > 59) badTime();
    int fraction = 0;
    if (take('.')) {
        if (!digit()) badTime();
        int scale = 100;
        while (digit()) {
            fraction += number(1) * scale;
            scale /= 10;
        }
    }
    int offset = 0;
    if (!take('Z') && !take('z')) {
        const bool west = take('-');
        if (!west && !take('+')) badTime();
        const int h = number(2);
        take(':');
        const int min = number(2);
        if (h > 23 || min > 59) badTime();
        offset = (h * 60 + min) * (west ? -1 : 1);
    }
    if (!s.empty()) badTime();
    const std::int64_t daysSinceEpoch = sys_days{date}.time_since_epoch().count() + (y / 400) * cycleDays;
    const auto ms = daysSinceEpoch * dayMs + ((hour * 60 + minute - offset) * 60 + second) * 1000 + fraction;
    if (ms < -dateLimit || ms > dateLimit) badTime();
    return ms;
}

std::string formatUtc(const Json& value) {
    using namespace std::chrono;
    const auto ms = milliseconds{asDate(value)};
    const auto date = floor<days>(ms);
    const auto cycles = date.count() / cycleDays;
    const year_month_day ymd{sys_days{days{date.count() % cycleDays}}};
    const int y = int(ymd.year()) + static_cast<int>(cycles) * 400;
    const hh_mm_ss time{ms - date};
    char result[40];
    std::snprintf(result, sizeof(result),
        y >= 0 && y <= 9999 ? "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ" : "%+07d-%02u-%02uT%02d:%02d:%02d.%03dZ",
        y, unsigned(ymd.month()), unsigned(ymd.day()), int(time.hours().count()), int(time.minutes().count()),
        int(time.seconds().count()), int(time.subseconds().count()));
    return result;
}

std::string sha256(const std::string& input) {
    constexpr char hex[] = "0123456789abcdef";
    std::string output;
    output.reserve(64);
    for (auto byte : digestOf(input)) {
        output += hex[byte >> 4];
        output += hex[byte & 15];
    }
    return output;
}

std::string createContractId(const std::string& kind, const Json& options) {
    if (!knownKind(kind)) throw ProtocolException("Unknown contract kind: " + kind);
    const auto ms = asDate(options.value("now", Json(nullptr)));
    return encode(kind, ms, randomBytes(options));
}

std::string createDeterministicContractId(const std::string& kind, const std::string& key,
                                          const std::string& createdAt) {
    if (!knownKind(kind)) throw ProtocolException("Unknown contract kind: " + kind);
    const auto digest = digestOf(key);
    Random bytes{};
    std::copy_n(digest.begin(), bytes.size(), bytes.begin());
    return encode(kind, asDate(createdAt), bytes);
}

bool isContractIdForKind(const Json& value, const std::string& kind) {
    if (!value.is_string() || !knownKind(kind)) return false;
    const std::string_view id(value.get_ref<const std::string&>());
    return id.size() == kind.size() + 27 && id.starts_with(kind) && id[kind.size()] == '_' &&
           id.find_first_not_of(alphabet, kind.size() + 1) == std::string_view::npos;
}

} // namespace agent_protocols
