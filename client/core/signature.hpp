#pragma once

#include <string>

namespace openspeak {

/// Whether `signature` was made for `message` with the private part of this Ed25519 key. Key and
/// signature are in Base64; anything that is neither is no valid signature.
bool validSignature(const std::string& publicKey, const std::string& message, const std::string& signature);

}  // namespace openspeak
