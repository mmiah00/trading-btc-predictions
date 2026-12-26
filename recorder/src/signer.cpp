#include "signer.hpp"
#include "util.hpp"
#include <fstream>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <stdexcept>

Signer::Signer(const std::string& id_file, const std::string& key_file) {
    std::ifstream in(id_file);
    if (!(in >> key_id_)) throw std::runtime_error("cannot read Key ID from " + id_file);
    FILE* f = std::fopen(key_file.c_str(), "r");
    if (!f) throw std::runtime_error("cannot open private key " + key_file);
    EVP_PKEY* k = PEM_read_PrivateKey(f, nullptr, nullptr, nullptr);
    std::fclose(f);
    if (!k) throw std::runtime_error("not a valid private key: " + key_file);
    key_.reset(k, EVP_PKEY_free);
}

std::vector<std::pair<std::string, std::string>> Signer::headers(const std::string& method, const std::string& path) const {
    std::string ts = std::to_string(now_ns() / 1'000'000), msg = ts + method + path;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_PKEY_CTX* pc = nullptr;
    bool rsa = EVP_PKEY_base_id(key_.get()) == EVP_PKEY_RSA;
    bool ok = EVP_DigestSignInit(ctx.get(), &pc, rsa ? EVP_sha256() : nullptr, nullptr, key_.get()) == 1;
    if (ok && rsa)
        ok = EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PSS_PADDING) == 1 &&
             EVP_PKEY_CTX_set_rsa_pss_saltlen(pc, RSA_PSS_SALTLEN_DIGEST) == 1;
    size_t n = 0;
    auto* m = reinterpret_cast<const unsigned char*>(msg.data());
    ok = ok && EVP_DigestSign(ctx.get(), nullptr, &n, m, msg.size()) == 1;
    std::vector<unsigned char> sig(n);
    ok = ok && EVP_DigestSign(ctx.get(), sig.data(), &n, m, msg.size()) == 1;
    if (!ok) throw std::runtime_error("signing failed");
    std::vector<unsigned char> b64(4 * ((n + 2) / 3) + 1);
    int len = EVP_EncodeBlock(b64.data(), sig.data(), int(n));
    return {{"KALSHI-ACCESS-KEY", key_id_},
            {"KALSHI-ACCESS-SIGNATURE", std::string(reinterpret_cast<char*>(b64.data()), len)},
            {"KALSHI-ACCESS-TIMESTAMP", ts}};
}
