#include <doctest/doctest.h>

#include <string>

#include "core/signature.hpp"

using namespace openspeak;

TEST_CASE("only the signature of this key for this text is valid") {
    // The second example of RFC 8032, 7.1.
    const std::string key = "PUAXw+hDiVqStwqnTRt+vJyYLM8uxJaMwM1V8Sr0Zgw=";
    const std::string signature = "kqAJqfDUyrhyDoILX2QlQKKye1QWUD+Ps3YiI+vbadoIWsHkPhWZbkWPNhPQ8R2MOHsurrQwKu6wDSkWErsMAA==";
    CHECK(validSignature(key, "\x72", signature));
    CHECK_FALSE(validSignature(key, "\x73", signature));
    CHECK_FALSE(validSignature(key, "", signature));
    auto other = key;
    other[0] = 'Q';
    CHECK_FALSE(validSignature(other, "\x72", signature));
    auto changed = signature;
    changed[0] = 'l';
    CHECK_FALSE(validSignature(key, "\x72", changed));
}

TEST_CASE("what is no key or signature is not valid") {
    const std::string key = "PUAXw+hDiVqStwqnTRt+vJyYLM8uxJaMwM1V8Sr0Zgw=";
    CHECK_FALSE(validSignature("", "", ""));
    CHECK_FALSE(validSignature(key, "text", ""));
    CHECK_FALSE(validSignature(key, "text", "<html>no such file</html>"));
    CHECK_FALSE(validSignature(key, "text", key));
    CHECK_FALSE(validSignature("AAAA", "text", std::string(88, 'A')));
}
