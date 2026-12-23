#include "core/log.hpp"

#include <doctest/doctest.h>

#include <string>

using namespace openspeak;

TEST_CASE("only the beginning of a long text of the server gets into the log") {
    CHECK(log::brief("") == "");
    CHECK(log::brief("wrong password") == "wrong password");
    CHECK(log::brief(std::string(200, 'x')) == std::string(200, 'x'));
    CHECK(log::brief(std::string(201, 'x')) == std::string(200, 'x') + "...");
    CHECK(log::brief(std::string(1'000'000, 'x')).size() == 203);

    // Not half a character: the two bytes of the letter are the 200th and the 201st.
    CHECK(log::brief(std::string(199, 'x') + "\xC3\xA4" + "yz") == std::string(199, 'x') + "...");
}
