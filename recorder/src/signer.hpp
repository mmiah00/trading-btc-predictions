#pragma once
#include <memory>
#include <openssl/evp.h>
#include <string>
#include <utility>
#include <vector>

// Signs Kalshi requests with an Ed25519 or RSA key.
class Signer {
public:
    Signer(const std::string& key_id_file, const std::string& private_key_file);
    // Header name/value pairs. `path` excludes the query string.
    std::vector<std::pair<std::string, std::string>> headers(const std::string& method, const std::string& path) const;

private:
    std::string key_id_;
    std::shared_ptr<EVP_PKEY> key_;
};
