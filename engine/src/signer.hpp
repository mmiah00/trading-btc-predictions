#pragma once
#include <cstdint>
#include <ctime>
#include <memory>
#include <openssl/evp.h>
#include <string>
#include <utility>
#include <vector>

inline int64_t wall_ns() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

// Signs Kalshi requests with an Ed25519 or RSA key. The same method as recorder/src/signer.cpp, with the time passed
// in so tests can check the signature. Refuses a private key that other users on the computer can read.
class Signer {
public:
    Signer(const std::string& key_id_file, const std::string& private_key_file);
    // Header name/value pairs. `path` is the full path without the query string, e.g. "/trade-api/v2/portfolio/balance".
    std::vector<std::pair<std::string, std::string>> headers(const std::string& method, const std::string& path, int64_t now_ms) const;
    // The key's ID, as Kalshi lists it (GET /api_keys). Not a secret, but no need to print it.
    const std::string& key_id() const { return key_id_; }
    static std::string message(int64_t now_ms, const std::string& method, const std::string& path) {
        return std::to_string(now_ms) + method + path;
    }

private:
    std::string key_id_;
    std::shared_ptr<EVP_PKEY> key_;
};
