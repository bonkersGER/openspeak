#include "core/signature.hpp"

#include <memory>

#include <openssl/evp.h>

#include "core/profile.hpp"

namespace openspeak {
namespace {

struct PkeyFree {
    void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
struct MdCtxFree {
    void operator()(EVP_MD_CTX* ctx) const { EVP_MD_CTX_free(ctx); }
};

const unsigned char* bytes(const std::string& text) { return reinterpret_cast<const unsigned char*>(text.data()); }

}  // namespace

bool validSignature(const std::string& publicKey, const std::string& message, const std::string& signature) {
    const auto rawKey = fromBase64(publicKey);
    const auto rawSignature = fromBase64(signature);
    if (!rawKey || rawKey->size() != 32 || !rawSignature || rawSignature->size() != 64)
        return false;
    const std::unique_ptr<EVP_PKEY, PkeyFree> key{
        EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, bytes(*rawKey), rawKey->size())};
    const std::unique_ptr<EVP_MD_CTX, MdCtxFree> ctx{EVP_MD_CTX_new()};
    return key && ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
           EVP_DigestVerify(ctx.get(), bytes(*rawSignature), rawSignature->size(), bytes(message), message.size()) == 1;
}

}  // namespace openspeak
